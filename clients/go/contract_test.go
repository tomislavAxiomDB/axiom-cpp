package axiom

import (
	"bytes"
	"context"
	"errors"
	"io"
	"strings"
	"testing"
	"time"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/grpc"
	"google.golang.org/grpc/metadata"
	"google.golang.org/protobuf/proto"
)

var lostReply = errors.New("reply lost after possible submission")

type action func(proto.Message) (proto.Message, error)
type call struct {
	method  string
	payload []byte
}
type fakeConn struct {
	actions []action
	calls   []call
	stream  grpc.ClientStream
}

func (f *fakeConn) Invoke(ctx context.Context, method string, request, response any, _ ...grpc.CallOption) error {
	if _, ok := ctx.Deadline(); !ok {
		return errors.New("missing deadline")
	}
	payload, _ := (proto.MarshalOptions{Deterministic: true}).Marshal(request.(proto.Message))
	f.calls = append(f.calls, call{method, payload})
	if len(f.actions) == 0 {
		return errors.New("unexpected RPC")
	}
	act := f.actions[0]
	f.actions = f.actions[1:]
	result, err := act(request.(proto.Message))
	if err != nil {
		return err
	}
	proto.Merge(response.(proto.Message), result)
	return nil
}
func (f *fakeConn) NewStream(context.Context, *grpc.StreamDesc, string, ...grpc.CallOption) (grpc.ClientStream, error) {
	return f.stream, nil
}
func reply(code pb.ResultCode, uncertain bool) action {
	return func(proto.Message) (proto.Message, error) {
		return &pb.WriteResponse{Outcome: &pb.Outcome{Code: code, OutcomeUncertain: uncertain}}, nil
	}
}
func lost(proto.Message) (proto.Message, error) { return nil, lostReply }
func setup(t *testing.T) (*Client, *Session, *fakeConn) {
	t.Helper()
	conn := new(fakeConn)
	client, err := New(conn, Limits{time.Second, 4096, 8192})
	if err != nil {
		t.Fatal(err)
	}
	session, err := client.RestoreSession(SessionState{Version: 1, ID: strings.Repeat("a", 64), ExpiresUnixMS: 100000, Next: 1}, nil)
	if err != nil {
		t.Fatal(err)
	}
	return client, session, conn
}
func put(value string) *pb.PutRequest {
	return &pb.PutRequest{Key: []byte("k\x00"), Value: []byte(value), Policy: &pb.WritePolicy{Durability: pb.Durability_DURABILITY_SYNC}}
}
func requireError(t *testing.T, err, expected error) {
	t.Helper()
	if !errors.Is(err, expected) {
		t.Fatalf("error %v, expected %v", err, expected)
	}
}
func stateOf(t *testing.T, s *Session) SessionState {
	t.Helper()
	v, err := s.State()
	if err != nil {
		t.Fatal(err)
	}
	return v
}

func TestRetainedRetryAndRestore(t *testing.T) {
	client, session, conn := setup(t)
	ctx := context.Background()
	conn.actions = []action{lost, reply(pb.ResultCode_RESULT_NOT_FOUND, false), reply(pb.ResultCode_RESULT_OK, false)}
	request := put("v\xff")
	_, err := session.Execute(ctx, request)
	requireError(t, err, lostReply)
	request.Value[0] = 'X'
	_, err = session.Execute(ctx, request)
	requireError(t, err, ErrPending)
	saved := stateOf(t, session)
	restored, err := client.RestoreSession(saved, nil)
	if err != nil {
		t.Fatal(err)
	}
	saved.Pending.Request[0] ^= 1 // Restored state owns its payload.
	_, err = restored.RetryPending(ctx)
	var engine *EngineError
	if !errors.As(err, &engine) || stateOf(t, restored).Pending == nil {
		t.Fatal("later rejection erased uncertainty", err)
	}
	if _, err = restored.RetryPending(ctx); err != nil {
		t.Fatal(err)
	}
	if stateOf(t, restored).Next != 2 || stateOf(t, restored).Pending != nil {
		t.Fatal("receipt not settled")
	}
	for _, c := range conn.calls {
		if !bytes.Equal(c.payload, conn.calls[0].payload) {
			t.Fatal("retry changed bytes")
		}
	}
}
func TestDefiniteRejectAndBounds(t *testing.T) {
	_, session, conn := setup(t)
	ctx := context.Background()
	conn.actions = []action{reply(pb.ResultCode_RESULT_BUSY, false), reply(pb.ResultCode_RESULT_OK, false)}
	_, err := session.Execute(ctx, put("v"))
	var engine *EngineError
	if !errors.As(err, &engine) {
		t.Fatal(err)
	}
	if s := stateOf(t, session); s.Next != 1 || s.Pending != nil {
		t.Fatal(s)
	}
	_, err = session.Execute(ctx, put(strings.Repeat("v", 4096)))
	requireError(t, err, ErrTooLarge)
	if stateOf(t, session).Pending != nil || len(conn.calls) != 1 {
		t.Fatal("oversize submitted")
	}
	if _, err = session.Execute(ctx, put("changed")); err != nil {
		t.Fatal(err)
	}
}
func TestUnknownOutcomeRetainsPending(t *testing.T) {
	for _, act := range []action{reply(pb.ResultCode_RESULT_IO_ERROR, true),
		func(proto.Message) (proto.Message, error) { return &pb.WriteResponse{}, nil }} {
		_, session, conn := setup(t)
		conn.actions = []action{act}
		if _, err := session.Execute(context.Background(), put("v")); err == nil {
			t.Fatal("unknown outcome accepted")
		}
		if stateOf(t, session).Pending == nil {
			t.Fatal("pending lost")
		}
	}
}
func TestSaveFailureRetainsExactRequest(t *testing.T) {
	_, session, conn := setup(t)
	ctx := context.Background()
	conn.actions = []action{reply(pb.ResultCode_RESULT_OK, false), reply(pb.ResultCode_RESULT_OK, false)}
	failed := false
	session.save = func(s SessionState) error {
		if s.Next == 2 && !failed {
			failed = true
			return lostReply
		}
		return nil
	}
	_, err := session.Execute(ctx, put("v"))
	requireError(t, err, lostReply)
	if stateOf(t, session).Pending == nil {
		t.Fatal("receipt lost after persistence failure")
	}
	if _, err = session.RetryPending(ctx); err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(conn.calls[0].payload, conn.calls[1].payload) {
		t.Fatal("retry changed")
	}
}
func TestIndependentSessionsProgress(t *testing.T) {
	_, first, conn := setup(t)
	_, second, other := setup(t)
	entered, release, done := make(chan struct{}), make(chan struct{}), make(chan error, 1)
	conn.actions = []action{func(proto.Message) (proto.Message, error) {
		close(entered)
		<-release
		return &pb.WriteResponse{Outcome: &pb.Outcome{}}, nil
	}}
	other.actions = []action{reply(pb.ResultCode_RESULT_OK, false)}
	go func() { _, err := first.Execute(context.Background(), put("first")); done <- err }()
	defer func() {
		close(release)
		select {
		case err := <-done:
			if err != nil {
				t.Error(err)
			}
		case <-time.After(3 * time.Second):
			t.Error("held call did not drain")
		}
	}()
	select {
	case <-entered:
	case <-time.After(3 * time.Second):
		t.Fatal("held call did not enter")
	}
	_, err := first.Execute(context.Background(), put("again"))
	requireError(t, err, ErrBusy)
	if _, err := second.Execute(context.Background(), put("independent")); err != nil {
		t.Fatal(err)
	}
	// Identity remains readable while the request owner mutates session state.
	if len(first.ID()) != 64 {
		t.Fatal("identity changed")
	}
}

type fakeStream struct {
	items []any
	ctx   context.Context
}

func (*fakeStream) Header() (metadata.MD, error) { return nil, nil }
func (*fakeStream) Trailer() metadata.MD         { return nil }
func (*fakeStream) CloseSend() error             { return nil }
func (s *fakeStream) Context() context.Context   { return s.ctx }
func (*fakeStream) SendMsg(any) error            { return nil }
func (s *fakeStream) RecvMsg(target any) error {
	if len(s.items) == 0 {
		return io.EOF
	}
	next := s.items[0]
	s.items = s.items[1:]
	if err, ok := next.(error); ok {
		return err
	}
	proto.Merge(target.(proto.Message), next.(proto.Message))
	return nil
}
func record() *pb.ScanItem {
	return &pb.ScanItem{Item: &pb.ScanItem_Record{Record: &pb.Record{Key: []byte("k"), Value: []byte("v")}}}
}
func summary(rows uint64) *pb.ScanItem {
	return &pb.ScanItem{Item: &pb.ScanItem_Summary{Summary: &pb.ScanSummary{Outcome: &pb.Outcome{}, Rows: rows}}}
}
func TestScanCompletion(t *testing.T) {
	cases := []struct {
		name  string
		items []any
		ok    bool
	}{
		{"complete", []any{record(), summary(1)}, true},
		{"missing", []any{record()}, false},
		{"transport-after-summary", []any{record(), summary(1), lostReply}, false},
		{"data-after-summary", []any{summary(0), record()}, false},
		{"wrong-count", []any{record(), summary(2)}, false},
		{"too-many", []any{record(), record(), summary(2)}, false},
		{"empty-item", []any{&pb.ScanItem{}}, false},
	}
	for _, c := range cases {
		t.Run(c.name, func(t *testing.T) {
			client, _, conn := setup(t)
			conn.stream = &fakeStream{items: c.items}
			scan, err := client.Scan(context.Background(), &pb.ScanRequest{Limit: 1})
			if err != nil {
				t.Fatal(err)
			}
			defer scan.Close()
			for scan.Next() {
			}
			if scan.Complete() != c.ok || (scan.Err() == nil) != c.ok {
				t.Fatal(scan.Complete(), scan.Err())
			}
		})
	}
}

func transactionFor(s *Session) *Transaction {
	return &Transaction{session: s, ref: &pb.TransactionRef{SessionId: s.ID(), TransactionId: strings.Repeat("b", 32)},
		policy: &pb.WritePolicy{Durability: pb.Durability_DURABILITY_SYNC}, next: 1}
}
func TestStagingAndCommitReceipts(t *testing.T) {
	_, session, conn := setup(t)
	tx := transactionFor(session)
	ctx := context.Background()
	conn.actions = []action{lost, func(proto.Message) (proto.Message, error) {
		return &pb.TransactionWriteResponse{Outcome: &pb.Outcome{Code: pb.ResultCode_RESULT_BUSY}, OperationRecorded: true, Replayed: true}, nil
	},
		func(proto.Message) (proto.Message, error) {
			return &pb.TransactionWriteResponse{Outcome: &pb.Outcome{}, OperationRecorded: true}, nil
		},
		lost, reply(pb.ResultCode_RESULT_OK, false)}
	_, err := tx.Write(ctx, pb.TransactionMutationKind_TRANSACTION_PUT, []byte("k"), []byte("v"))
	requireError(t, err, lostReply)
	if _, err = tx.RetryPending(ctx); err == nil {
		t.Fatal("recorded engine error omitted")
	}
	if tx.next != 2 || session.state.Next != 1 {
		t.Fatal("staging changed parent sequence")
	}
	if _, err = tx.Write(ctx, pb.TransactionMutationKind_TRANSACTION_PUT, []byte("k2"), []byte("v2")); err != nil {
		t.Fatal(err)
	}
	_, err = tx.Commit(ctx)
	requireError(t, err, lostReply)
	requireError(t, tx.Abort(ctx), ErrPending)
	_, err = tx.Write(ctx, pb.TransactionMutationKind_TRANSACTION_DELETE, []byte("k"), nil)
	requireError(t, err, ErrPending)
	response, err := tx.Commit(ctx)
	if err != nil {
		t.Fatal(err)
	}
	response.Outcome.Code = pb.ResultCode_RESULT_IO_ERROR
	response, err = tx.Commit(ctx)
	if err != nil || response.Outcome.Code != pb.ResultCode_RESULT_OK || len(conn.calls) != 5 {
		t.Fatal("commit cache mutated", err)
	}
	if !bytes.Equal(conn.calls[0].payload, conn.calls[1].payload) || !bytes.Equal(conn.calls[3].payload, conn.calls[4].payload) {
		t.Fatal("retry changed bytes")
	}
}
func TestSettledCommitCannotRestamp(t *testing.T) {
	_, session, conn := setup(t)
	tx := transactionFor(session)
	ctx := context.Background()
	conn.actions = []action{lost, reply(pb.ResultCode_RESULT_OK, false)}
	_, err := tx.Commit(ctx)
	requireError(t, err, lostReply)
	if _, err = session.RetryPending(ctx); err != nil {
		t.Fatal(err)
	}
	_, err = tx.Commit(ctx)
	requireError(t, err, ErrPending)
	if len(conn.calls) != 2 {
		t.Fatal("commit acquired a new token")
	}
}
func TestLocalCommitRejectionDoesNotFreeze(t *testing.T) {
	_, session, conn := setup(t)
	tx := transactionFor(session)
	ctx := context.Background()
	conn.actions = []action{lost, func(proto.Message) (proto.Message, error) {
		return &pb.AbortTransactionResponse{Outcome: &pb.Outcome{}}, nil
	}}
	_, err := session.Execute(ctx, put("pending"))
	requireError(t, err, lostReply)
	_, err = tx.Commit(ctx)
	requireError(t, err, ErrPending)
	if tx.commitStarted {
		t.Fatal("unsent commit froze transaction")
	}
	if err = tx.Abort(ctx); err != nil {
		t.Fatal(err)
	}
}
func TestTransactionScanOwnershipAndBudget(t *testing.T) {
	client, session, conn := setup(t)
	tx := transactionFor(session)
	ctx := context.Background()
	conn.stream = &fakeStream{items: []any{record(), summary(1)}}
	scan, err := tx.Scan(ctx, &pb.TransactionScanRequest{Limit: 1})
	if err != nil {
		t.Fatal(err)
	}
	_, err = tx.Get(ctx, []byte("k"), false)
	requireError(t, err, ErrBusy)
	scan.Close()
	_, err = tx.Scan(ctx, &pb.TransactionScanRequest{})
	requireError(t, err, ErrIncompleteScan)
	if !tx.mu.TryLock() {
		t.Fatal("setup failure retained ownership")
	}
	tx.mu.Unlock()
	client.limits.MaxResponseBytes = proto.Size(record())
	conn.stream = &fakeStream{items: []any{record(), summary(1)}}
	scan, err = client.Scan(ctx, &pb.ScanRequest{Limit: 1})
	if err != nil {
		t.Fatal(err)
	}
	for scan.Next() {
	}
	requireError(t, scan.Err(), ErrIncompleteScan)
}
func TestNamespaceAndCommitShareSequence(t *testing.T) {
	_, session, conn := setup(t)
	ctx := context.Background()
	conn.actions = []action{reply(pb.ResultCode_RESULT_OK, false), reply(pb.ResultCode_RESULT_OK, false),
		reply(pb.ResultCode_RESULT_OK, false), lost, reply(pb.ResultCode_RESULT_OK, false)}
	if _, err := session.Execute(ctx, put("v")); err != nil {
		t.Fatal(err)
	}
	if _, err := session.Execute(ctx, &pb.CreateNamespaceRequest{NamespaceName: "n"}); err != nil {
		t.Fatal(err)
	}
	if _, err := transactionFor(session).Commit(ctx); err != nil {
		t.Fatal(err)
	}
	drop := &pb.DropNamespaceRequest{NamespaceName: "n", ExpectedId: 17}
	_, err := session.Execute(ctx, drop)
	requireError(t, err, lostReply)
	drop.ExpectedId = 18
	_, err = session.Execute(ctx, drop)
	requireError(t, err, ErrPending)
	if _, err = session.RetryPending(ctx); err != nil {
		t.Fatal(err)
	}
	for i, c := range conn.calls {
		request := newRequest(strings.TrimPrefix(c.method, "/axiom.rpc.v1.Axiom/"))
		if err := proto.Unmarshal(c.payload, request); err != nil {
			t.Fatal(err)
		}
		_, token, _ := mutation(request)
		number := uint64(i + 1)
		if i == 4 {
			number = 4
		}
		if token.RequestNumber != number {
			t.Fatal("shared sequence mismatch")
		}
	}
	if !bytes.Equal(conn.calls[3].payload, conn.calls[4].payload) {
		t.Fatal("drop retry changed identity")
	}
}
