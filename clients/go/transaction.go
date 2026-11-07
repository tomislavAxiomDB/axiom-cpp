package axiom

import (
	"bytes"
	"context"
	"errors"
	"math"
	"sync"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/protobuf/proto"
)

// Transaction holds ephemeral staging state. Its commit uses the parent
// session's durable retry sequence; staging has a separate ephemeral sequence.
type Transaction struct {
	session                                    *Session
	ref                                        *pb.TransactionRef
	policy                                     *pb.WritePolicy
	next                                       uint64
	exhausted, uncertain, ended, commitStarted bool
	commitNumber                               uint64
	pending                                    []byte
	committed                                  *pb.WriteResponse
	mu                                         sync.Mutex
}

func (s *Session) BeginTransaction(ctx context.Context, request *pb.BeginTransactionRequest) (*Transaction, error) {
	if !s.mu.TryLock() {
		return nil, ErrBusy
	}
	defer s.mu.Unlock()
	if s.state.Closed || s.state.Pending != nil {
		return nil, ErrPending
	}
	if err := s.client.request(request); err != nil {
		return nil, err
	}
	owned := proto.Clone(request).(*pb.BeginTransactionRequest)
	owned.SessionId = s.id
	response := new(pb.BeginTransactionResponse)
	// A lost Begin reply is never retried implicitly: private state expires.
	if err := s.client.rpc(ctx, "BeginTransaction", owned, response); err != nil {
		return nil, err
	}
	if err := outcome(response.Outcome); err != nil {
		return nil, err
	}
	if len(response.TransactionId) != 32 || !validID(response.TransactionId+response.TransactionId) || owned.Policy == nil {
		return nil, ErrProtocol
	}
	return &Transaction{session: s, ref: &pb.TransactionRef{SessionId: s.id, TransactionId: response.TransactionId,
		NamespaceName: owned.NamespaceName}, policy: owned.Policy, next: 1}, nil
}
func (t *Transaction) ready() error {
	if t.ended || t.commitStarted || t.pending != nil {
		return ErrPending
	}
	return nil
}
func (t *Transaction) Get(ctx context.Context, key []byte, forUpdate bool) (*pb.TransactionGetResponse, error) {
	if !t.mu.TryLock() {
		return nil, ErrBusy
	}
	defer t.mu.Unlock()
	if err := t.ready(); err != nil {
		return nil, err
	}
	response := new(pb.TransactionGetResponse)
	if err := t.session.client.rpc(ctx, "TransactionGet", &pb.TransactionGetRequest{Transaction: t.ref, Key: key, ForUpdate: forUpdate}, response); err != nil {
		return nil, err
	}
	return response, outcome(response.Outcome)
}
func (t *Transaction) Write(ctx context.Context, kind pb.TransactionMutationKind, key, value []byte) (*pb.TransactionWriteResponse, error) {
	if !t.mu.TryLock() {
		return nil, ErrBusy
	}
	defer t.mu.Unlock()
	if t.ended || t.commitStarted || t.exhausted {
		return nil, ErrPending
	}
	request := &pb.TransactionWriteRequest{Transaction: t.ref, OperationNumber: t.next, Kind: kind, Key: key, Value: value}
	if err := t.session.client.request(request); err != nil {
		return nil, err
	}
	payload, err := (proto.MarshalOptions{Deterministic: true}).Marshal(request)
	if err != nil {
		return nil, err
	}
	if t.pending != nil && !bytes.Equal(t.pending, payload) {
		return nil, ErrPending
	}
	if t.pending == nil {
		t.pending = payload
		t.uncertain = false
	}
	return t.sendStaged(ctx)
}
func (t *Transaction) RetryPending(ctx context.Context) (*pb.TransactionWriteResponse, error) {
	if !t.mu.TryLock() {
		return nil, ErrBusy
	}
	defer t.mu.Unlock()
	if t.pending == nil || t.ended || t.commitStarted {
		return nil, ErrPending
	}
	return t.sendStaged(ctx)
}
func (t *Transaction) sendStaged(ctx context.Context) (*pb.TransactionWriteResponse, error) {
	uncertain := t.uncertain
	t.uncertain = true
	request := new(pb.TransactionWriteRequest)
	if err := proto.Unmarshal(t.pending, request); err != nil {
		return nil, err
	}
	response := new(pb.TransactionWriteResponse)
	if err := t.session.client.rpc(ctx, "TransactionWrite", request, response); err != nil {
		return nil, err
	}
	if response.Outcome == nil {
		return nil, ErrProtocol
	}
	if response.OperationRecorded {
		if t.next == math.MaxUint64 {
			t.exhausted = true
		} else {
			t.next++
		}
		t.pending = nil
		t.uncertain = false
	} else if response.Outcome.Code == pb.ResultCode_RESULT_OK {
		return nil, ErrProtocol
	} else if !uncertain && !response.Outcome.OutcomeUncertain {
		t.pending = nil
		t.uncertain = false
	}
	return response, outcome(response.Outcome)
}
func (t *Transaction) Scan(ctx context.Context, request *pb.TransactionScanRequest) (*Scan, error) {
	if !t.mu.TryLock() {
		return nil, ErrBusy
	}
	if err := t.ready(); err != nil {
		t.mu.Unlock()
		return nil, err
	}
	if err := t.session.client.request(request); err != nil {
		t.mu.Unlock()
		return nil, err
	}
	owned := proto.Clone(request).(*pb.TransactionScanRequest)
	owned.Transaction = proto.Clone(t.ref).(*pb.TransactionRef)
	stream, err := t.session.client.startScan(ctx, "TransactionScan", owned, owned.Limit, t.mu.Unlock)
	if err != nil {
		t.mu.Unlock()
	}
	return stream, err
}
func (t *Transaction) Commit(ctx context.Context) (*pb.WriteResponse, error) {
	if !t.mu.TryLock() {
		return nil, ErrBusy
	}
	defer t.mu.Unlock()
	if t.committed != nil {
		return proto.Clone(t.committed).(*pb.WriteResponse), nil
	}
	if t.ended || t.pending != nil {
		return nil, ErrPending
	}
	var expected *uint64
	if t.commitStarted {
		expected = &t.commitNumber
	}
	response, err := t.session.execute(ctx, &pb.CommitTransactionRequest{Transaction: t.ref, Policy: t.policy}, expected,
		func(number uint64) { t.commitNumber = number; t.commitStarted = true })
	if err != nil {
		return response, err
	}
	t.committed = response
	t.ended = true
	return proto.Clone(response).(*pb.WriteResponse), nil
}
func (t *Transaction) Abort(ctx context.Context) error {
	if !t.mu.TryLock() {
		return ErrBusy
	}
	defer t.mu.Unlock()
	if t.commitStarted {
		return ErrPending
	}
	t.ended = true
	response := new(pb.AbortTransactionResponse)
	if err := t.session.client.rpc(ctx, "AbortTransaction", &pb.AbortTransactionRequest{Transaction: t.ref}, response); err != nil {
		return err
	}
	err := outcome(response.Outcome)
	var engine *EngineError
	if errors.As(err, &engine) && engine.Code == pb.ResultCode_RESULT_NOT_FOUND && !engine.Uncertain {
		err = nil
	}
	if err == nil {
		t.pending = nil
		t.uncertain = false
	}
	return err
}
