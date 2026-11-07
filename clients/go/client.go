// Package axiom provides the single-node native API with explicit deadlines,
// bounded responses and retained write receipts. It never retries implicitly.
package axiom

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"time"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials"
	"google.golang.org/protobuf/proto"
)

var (
	ErrBusy           = errors.New("another call owns this session or transaction")
	ErrPending        = errors.New("resolve the retained request before changing the operation")
	ErrProtocol       = errors.New("invalid or incomplete Axiom protocol response")
	ErrTooLarge       = errors.New("request exceeds the configured byte budget")
	ErrIncompleteScan = errors.New("scan did not complete with a matching summary and successful transport")
)

type EngineError struct {
	Code      pb.ResultCode
	Message   string
	Uncertain bool
}

func (e *EngineError) Error() string { return fmt.Sprintf("Axiom %s: %s", e.Code, e.Message) }
func outcome(o *pb.Outcome) error {
	if o == nil {
		return ErrProtocol
	}
	if o.Code != pb.ResultCode_RESULT_OK {
		return &EngineError{o.Code, o.Message, o.OutcomeUncertain}
	}
	if o.OutcomeUncertain {
		return ErrProtocol
	}
	return nil
}

// Limits apply to each call. MaxResponseBytes is cumulative for a scan.
type Limits struct {
	Timeout                           time.Duration
	MaxRequestBytes, MaxResponseBytes int
}

func (l Limits) validate() error {
	if l.Timeout <= 0 || l.MaxRequestBytes <= 0 || l.MaxResponseBytes <= 0 ||
		l.MaxRequestBytes > 1<<31-1 || l.MaxResponseBytes > 1<<31-1 {
		return errors.New("explicit positive timeout and signed-32-bit byte limits are required")
	}
	return nil
}

type Client struct {
	conn   grpc.ClientConnInterface
	owned  *grpc.ClientConn
	limits Limits
}

// New uses the caller's connection and never closes it. Dial creates an owned
// connection with the supplied CA and client identity.
func New(conn grpc.ClientConnInterface, limits Limits) (*Client, error) {
	if err := limits.validate(); err != nil {
		return nil, err
	}
	if conn == nil {
		return nil, errors.New("connection is required")
	}
	return &Client{conn: conn, limits: limits}, nil
}

func Dial(target string, roots, cert, key []byte, limits Limits) (*Client, error) {
	if err := limits.validate(); err != nil {
		return nil, err
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(roots) {
		return nil, errors.New("valid root certificates are required")
	}
	identity, err := tls.X509KeyPair(cert, key)
	if err != nil {
		return nil, err
	}
	conn, err := grpc.NewClient(target, grpc.WithTransportCredentials(credentials.NewTLS(&tls.Config{
		RootCAs: pool, Certificates: []tls.Certificate{identity}, MinVersion: tls.VersionTLS12})),
		grpc.WithDefaultCallOptions(grpc.MaxCallSendMsgSize(limits.MaxRequestBytes), grpc.MaxCallRecvMsgSize(limits.MaxResponseBytes)))
	if err != nil {
		return nil, err
	}
	return &Client{conn: conn, owned: conn, limits: limits}, nil
}
func (c *Client) Close() error {
	if c.owned != nil {
		return c.owned.Close()
	}
	return nil
}
func (c *Client) request(request proto.Message) error {
	if request == nil || !request.ProtoReflect().IsValid() {
		return errors.New("request is required")
	}
	if proto.Size(request) > c.limits.MaxRequestBytes {
		return ErrTooLarge
	}
	return nil
}
func (c *Client) rpc(ctx context.Context, method string, request, response proto.Message) error {
	if err := c.request(request); err != nil {
		return err
	}
	call, cancel := context.WithTimeout(ctx, c.limits.Timeout)
	defer cancel()
	if err := c.conn.Invoke(call, "/axiom.rpc.v1.Axiom/"+method, request, response,
		grpc.MaxCallSendMsgSize(c.limits.MaxRequestBytes), grpc.MaxCallRecvMsgSize(c.limits.MaxResponseBytes)); err != nil {
		return err
	}
	if proto.Size(response) > c.limits.MaxResponseBytes {
		return ErrProtocol
	}
	return nil
}
func (c *Client) Get(ctx context.Context, namespace string, key []byte) (*pb.GetResponse, error) {
	response := new(pb.GetResponse)
	if err := c.rpc(ctx, "Get", &pb.GetRequest{NamespaceName: namespace, Key: key}, response); err != nil {
		return nil, err
	}
	return response, outcome(response.Outcome)
}
func (c *Client) MultiGet(ctx context.Context, namespace string, keys [][]byte) (*pb.MultiGetResponse, error) {
	response := new(pb.MultiGetResponse)
	if err := c.rpc(ctx, "MultiGet", &pb.MultiGetRequest{NamespaceName: namespace, Keys: keys}, response); err != nil {
		return nil, err
	}
	if err := outcome(response.Outcome); err != nil {
		return response, err
	}
	if len(keys) != len(response.Results) {
		return nil, ErrProtocol
	}
	for _, result := range response.Results {
		if result == nil || result.Outcome == nil {
			return nil, ErrProtocol
		}
	}
	return response, nil
}
func (c *Client) ListNamespaces(ctx context.Context, limit uint64, afterID *uint32) (*pb.ListNamespacesResponse, error) {
	response := new(pb.ListNamespacesResponse)
	if err := c.rpc(ctx, "ListNamespaces", &pb.ListNamespacesRequest{Limit: limit, AfterId: afterID}, response); err != nil {
		return nil, err
	}
	return response, outcome(response.Outcome)
}
func (c *Client) Health(ctx context.Context) (*pb.HealthResponse, error) {
	response := new(pb.HealthResponse)
	if err := c.rpc(ctx, "Health", &pb.HealthRequest{}, response); err != nil {
		return nil, err
	}
	return response, outcome(response.Outcome)
}
func (c *Client) Metrics(ctx context.Context) (*pb.MetricsResponse, error) {
	response := new(pb.MetricsResponse)
	if err := c.rpc(ctx, "Metrics", &pb.MetricsRequest{}, response); err != nil {
		return nil, err
	}
	return response, outcome(response.Outcome)
}

// A SaveState callback must durably store the supplied state before returning.
// It runs under the session lock; it must not call back into that session.
type SaveState func(SessionState) error

func (c *Client) OpenSession(ctx context.Context, lifetimeMS uint64, save SaveState) (*Session, error) {
	response := new(pb.OpenSessionResponse)
	if err := c.rpc(ctx, "OpenSession", &pb.OpenSessionRequest{LifetimeMs: lifetimeMS}, response); err != nil {
		return nil, err
	}
	if err := outcome(response.Outcome); err != nil {
		return nil, err
	}
	if response.ServerApiVersion < 3 {
		return nil, ErrProtocol
	}
	session, err := c.RestoreSession(SessionState{Version: 1, ID: response.SessionId, ExpiresUnixMS: response.ExpiresUnixMs, Next: 1}, save)
	if err != nil {
		return nil, err
	}
	if err := session.persist(session.snapshot()); err != nil {
		return nil, err
	}
	return session, nil
}
