package axiom

import (
	"bytes"
	"context"
	"encoding/hex"
	"errors"
	"math"
	"sync"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/protobuf/proto"
)

type PendingRequest struct {
	Method    string `json:"method"`
	Request   []byte `json:"request"`
	Uncertain bool   `json:"uncertain"`
}

// SessionState belongs to one logical writer. Never restore it into concurrent
// writers or use an older snapshot after advancing its request number.
type SessionState struct {
	Version       int             `json:"version"`
	ID            string          `json:"session_id"`
	ExpiresUnixMS uint64          `json:"expires_unix_ms"`
	Next          uint64          `json:"next_request_number"`
	Closed        bool            `json:"closed"`
	Exhausted     bool            `json:"exhausted"`
	Pending       *PendingRequest `json:"pending"`
}
type Session struct {
	client *Client
	id     string
	state  SessionState
	save   SaveState
	mu     sync.Mutex
}

func validID(id string) bool {
	if len(id) != 64 {
		return false
	}
	for _, c := range id {
		if !(c >= '0' && c <= '9' || c >= 'a' && c <= 'f') {
			return false
		}
	}
	_, err := hex.DecodeString(id)
	return err == nil
}
func copyState(state SessionState) SessionState {
	if state.Pending != nil {
		p := *state.Pending
		p.Request = bytes.Clone(p.Request)
		state.Pending = &p
	}
	return state
}
func (s *Session) snapshot() SessionState { return copyState(s.state) }
func (s *Session) ID() string             { return s.id }
func (s *Session) State() (SessionState, error) {
	if !s.mu.TryLock() {
		return SessionState{}, ErrBusy
	}
	defer s.mu.Unlock()
	return s.snapshot(), nil
}
func (s *Session) persist(state SessionState) error {
	if s.save != nil {
		return s.save(copyState(state))
	}
	return nil
}
func newRequest(method string) proto.Message {
	switch method {
	case "Put":
		return new(pb.PutRequest)
	case "Delete":
		return new(pb.DeleteRequest)
	case "DeleteRange":
		return new(pb.DeleteRangeRequest)
	case "Write":
		return new(pb.WriteRequest)
	case "CreateNamespace":
		return new(pb.CreateNamespaceRequest)
	case "DropNamespace":
		return new(pb.DropNamespaceRequest)
	case "CommitTransaction":
		return new(pb.CommitTransactionRequest)
	}
	return nil
}
func mutation(request proto.Message) (string, *pb.RetryToken, error) {
	switch r := request.(type) {
	case *pb.PutRequest:
		return "Put", r.Retry, nil
	case *pb.DeleteRequest:
		return "Delete", r.Retry, nil
	case *pb.DeleteRangeRequest:
		return "DeleteRange", r.Retry, nil
	case *pb.WriteRequest:
		return "Write", r.Retry, nil
	case *pb.CreateNamespaceRequest:
		return "CreateNamespace", r.Retry, nil
	case *pb.DropNamespaceRequest:
		return "DropNamespace", r.Retry, nil
	case *pb.CommitTransactionRequest:
		return "CommitTransaction", &pb.RetryToken{SessionId: r.GetTransaction().GetSessionId(), RequestNumber: r.RequestNumber}, nil
	}
	return "", nil, errors.New("unsupported mutation request")
}
func stamp(request proto.Message, id string, number uint64) error {
	token := &pb.RetryToken{SessionId: id, RequestNumber: number}
	switch r := request.(type) {
	case *pb.PutRequest:
		r.Retry = token
	case *pb.DeleteRequest:
		r.Retry = token
	case *pb.DeleteRangeRequest:
		r.Retry = token
	case *pb.WriteRequest:
		r.Retry = token
	case *pb.CreateNamespaceRequest:
		r.Retry = token
	case *pb.DropNamespaceRequest:
		r.Retry = token
	case *pb.CommitTransactionRequest:
		if r.GetTransaction().GetSessionId() != id {
			return errors.New("transaction belongs to another session")
		}
		r.RequestNumber = number
	default:
		return errors.New("unsupported mutation request")
	}
	return nil
}
func (c *Client) RestoreSession(state SessionState, save SaveState) (*Session, error) {
	if state.Version != 1 || !validID(state.ID) || state.ExpiresUnixMS == 0 || state.Next == 0 || state.Exhausted && state.Next != math.MaxUint64 {
		return nil, errors.New("invalid saved session state")
	}
	if p := state.Pending; p != nil {
		if state.Closed || state.Exhausted || len(p.Request) > c.limits.MaxRequestBytes {
			return nil, ErrPending
		}
		request := newRequest(p.Method)
		if request == nil {
			return nil, errors.New("invalid saved mutation method")
		}
		if err := proto.Unmarshal(p.Request, request); err != nil {
			return nil, err
		}
		_, token, err := mutation(request)
		if err != nil || token.GetSessionId() != state.ID || token.GetRequestNumber() != state.Next {
			return nil, errors.New("saved request token differs from its session")
		}
	}
	return &Session{client: c, id: state.ID, state: copyState(state), save: save}, nil
}

// Execute takes an owned copy of a generated mutation request. Policy must be
// explicit. A second call can only repeat an identical unresolved mutation.
func (s *Session) Execute(ctx context.Context, request proto.Message) (*pb.WriteResponse, error) {
	return s.execute(ctx, request, nil, nil)
}
func (s *Session) execute(ctx context.Context, request proto.Message, expected *uint64, before func(uint64)) (*pb.WriteResponse, error) {
	if !s.mu.TryLock() {
		return nil, ErrBusy
	}
	defer s.mu.Unlock()
	if s.state.Closed || s.state.Exhausted || expected != nil && *expected != s.state.Next {
		return nil, ErrPending
	}
	if err := s.client.request(request); err != nil {
		return nil, err
	}
	owned := proto.Clone(request)
	if err := stamp(owned, s.state.ID, s.state.Next); err != nil {
		return nil, err
	}
	if err := s.client.request(owned); err != nil {
		return nil, err
	}
	method, _, err := mutation(owned)
	if err != nil {
		return nil, err
	}
	payload, err := (proto.MarshalOptions{Deterministic: true}).Marshal(owned)
	if err != nil {
		return nil, err
	}
	if p := s.state.Pending; p != nil && (p.Method != method || !bytes.Equal(p.Request, payload)) {
		return nil, ErrPending
	}
	if s.state.Pending == nil {
		s.state.Pending = &PendingRequest{Method: method, Request: payload}
	}
	if before != nil {
		before(s.state.Next)
	}
	return s.send(ctx)
}
func (s *Session) RetryPending(ctx context.Context) (*pb.WriteResponse, error) {
	if !s.mu.TryLock() {
		return nil, ErrBusy
	}
	defer s.mu.Unlock()
	if s.state.Pending == nil {
		return nil, ErrPending
	}
	return s.send(ctx)
}
func (s *Session) finish(advance bool) error {
	state := s.snapshot()
	state.Pending = nil
	if advance {
		if state.Next == math.MaxUint64 {
			state.Exhausted = true
		} else {
			state.Next++
		}
	}
	if err := s.persist(state); err != nil {
		return err
	}
	s.state = state
	return nil
}
func (s *Session) send(ctx context.Context) (*pb.WriteResponse, error) {
	pending := s.state.Pending
	uncertain := pending.Uncertain
	pending.Uncertain = true
	if err := s.persist(s.snapshot()); err != nil {
		return nil, err
	}
	request := newRequest(pending.Method)
	if err := proto.Unmarshal(pending.Request, request); err != nil {
		return nil, err
	}
	response := new(pb.WriteResponse)
	if err := s.client.rpc(ctx, pending.Method, request, response); err != nil {
		return nil, err
	}
	if err := outcome(response.Outcome); err != nil {
		var engine *EngineError
		if errors.As(err, &engine) && !uncertain && !engine.Uncertain {
			if saveErr := s.finish(false); saveErr != nil {
				return nil, saveErr
			}
		}
		return response, err
	}
	if err := s.finish(true); err != nil {
		return nil, err
	}
	return response, nil
}
func (s *Session) Close(ctx context.Context) error {
	if !s.mu.TryLock() {
		return ErrBusy
	}
	defer s.mu.Unlock()
	if s.state.Pending != nil {
		return ErrPending
	}
	s.state.Closed = true
	if err := s.persist(s.snapshot()); err != nil {
		return err
	}
	response := new(pb.CloseSessionResponse)
	if err := s.client.rpc(ctx, "CloseSession", &pb.CloseSessionRequest{SessionId: s.state.ID}, response); err != nil {
		return err
	}
	err := outcome(response.Outcome)
	var engine *EngineError
	if errors.As(err, &engine) && engine.Code == pb.ResultCode_RESULT_NOT_FOUND && !engine.Uncertain {
		return nil
	}
	return err
}
