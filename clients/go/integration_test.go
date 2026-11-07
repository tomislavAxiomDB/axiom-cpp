package axiom

import (
	"context"
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"testing"
	"time"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/grpc"
)

type loseOnce struct {
	grpc.ClientConnInterface
	method string
	lost   bool
}

func (c *loseOnce) Invoke(ctx context.Context, method string, request, response any, options ...grpc.CallOption) error {
	err := c.ClientConnInterface.Invoke(ctx, method, request, response, options...)
	if err == nil && method == "/axiom.rpc.v1.Axiom/"+c.method && !c.lost {
		c.lost = true
		return lostReply
	}
	return err
}
func persistFile(path string) SaveState {
	return func(state SessionState) error {
		data, err := json.Marshal(state)
		if err != nil {
			return err
		}
		temp, err := os.OpenFile(path+".tmp", os.O_CREATE|os.O_TRUNC|os.O_WRONLY, 0600)
		if err != nil {
			return err
		}
		_, err = temp.Write(data)
		if err == nil {
			err = temp.Sync()
		}
		closeErr := temp.Close()
		if err != nil {
			return err
		}
		if closeErr != nil {
			return closeErr
		}
		if err = os.Rename(path+".tmp", path); err != nil {
			return err
		}
		dir, err := os.Open(filepath.Dir(path))
		if err != nil {
			return err
		}
		defer dir.Close()
		return dir.Sync()
	}
}

func TestRealDaemon(t *testing.T) {
	address := os.Getenv("AXIOMSDK_ADDRESS")
	if address == "" {
		t.Skip("requires the shared daemon integration fixture")
	}
	read := func(name string) []byte {
		t.Helper()
		b, err := os.ReadFile(os.Getenv(name))
		if err != nil {
			t.Fatal(err)
		}
		return b
	}
	client, err := Dial(address, read("AXIOMSDK_CA"), read("AXIOMSDK_CERT"), read("AXIOMSDK_KEY"), Limits{time.Second, 16384, 65536})
	if err != nil {
		t.Fatal(err)
	}
	defer client.Close()
	ctx := context.Background()
	policy := &pb.WritePolicy{Durability: pb.Durability_DURABILITY_SYNC}
	path := func(name string) string { return filepath.Join(os.Getenv("AXIOMSDK_STATE"), name+".json") }
	open := func(name string) *Session {
		t.Helper()
		s, err := client.OpenSession(ctx, 60000, persistFile(path(name)))
		if err != nil {
			t.Fatal(err)
		}
		return s
	}
	lose := func(method string, operation func() error) {
		t.Helper()
		original := client.conn
		client.conn = &loseOnce{ClientConnInterface: original, method: method}
		defer func() { client.conn = original }()
		requireError(t, operation(), lostReply)
	}
	if os.Getenv("AXIOMSDK_PHASE") == "seed" {
		s := open("put")
		lose("Put", func() error {
			_, err := s.Execute(ctx, &pb.PutRequest{Key: []byte("go\x00\xff"), Value: []byte("value\x00\xff"), Policy: policy})
			return err
		})
		s = open("commit")
		tx, err := s.BeginTransaction(ctx, &pb.BeginTransactionRequest{Policy: policy, Mode: pb.TransactionMode_TRANSACTION_OPTIMISTIC})
		if err != nil {
			t.Fatal(err)
		}
		if _, err = tx.Write(ctx, pb.TransactionMutationKind_TRANSACTION_PUT, []byte("go-commit"), []byte("durable")); err != nil {
			t.Fatal(err)
		}
		value, err := tx.Get(ctx, []byte("go-commit"), false)
		if err != nil || string(value.GetValue()) != "durable" {
			t.Fatal(value, err)
		}
		scan, err := tx.Scan(ctx, &pb.TransactionScanRequest{Begin: []byte("go-commit"), End: []byte("go-commiu"), Limit: 16})
		if err != nil {
			t.Fatal(err)
		}
		count := 0
		for scan.Next() {
			count++
		}
		if !scan.Complete() || count != 1 {
			t.Fatal(scan.Err(), count)
		}
		lose("CommitTransaction", func() error { _, err := tx.Commit(ctx); return err })
		requireError(t, tx.Abort(ctx), ErrPending)
		s = open("namespace")
		lose("CreateNamespace", func() error {
			_, err := s.Execute(ctx, &pb.CreateNamespaceRequest{NamespaceName: "go-sdk"})
			return err
		})
		return
	}
	if os.Getenv("AXIOMSDK_PHASE") != "recover" {
		t.Fatal("unknown integration phase")
	}
	sessions := map[string]*Session{}
	for _, name := range []string{"put", "commit", "namespace"} {
		data, err := os.ReadFile(path(name))
		if err != nil {
			t.Fatal(err)
		}
		var saved SessionState
		if err = json.Unmarshal(data, &saved); err != nil {
			t.Fatal(err)
		}
		s, err := client.RestoreSession(saved, persistFile(path(name)))
		if err != nil {
			t.Fatal(err)
		}
		response, err := s.RetryPending(ctx)
		if err != nil || !response.GetReplayed() {
			t.Fatal(response, err)
		}
		sessions[name] = s
	}
	value, err := client.Get(ctx, "", []byte("go\x00\xff"))
	if err != nil || string(value.GetValue()) != "value\x00\xff" {
		t.Fatal(value, err)
	}
	value, err = client.Get(ctx, "", []byte("go-commit"))
	if err != nil || string(value.GetValue()) != "durable" {
		t.Fatal(value, err)
	}
	// The recovery half also verifies namespace identity and ordinary operations.
	finishIntegration(t, client, sessions["namespace"], policy, lose, open)
}

func finishIntegration(t *testing.T, client *Client, session *Session, policy *pb.WritePolicy,
	lose func(string, func() error), open func(string) *Session) {
	t.Helper()
	ctx := context.Background()
	find := func() uint32 {
		t.Helper()
		var after *uint32
		for {
			page, err := client.ListNamespaces(ctx, 1, after)
			if err != nil {
				t.Fatal(err)
			}
			for _, n := range page.Namespaces {
				if n.Name == "go-sdk" {
					return n.Id
				}
			}
			if page.NextAfterId == nil {
				t.Fatal("namespace missing")
			}
			after = page.NextAfterId
		}
	}
	id := find()
	lose("DropNamespace", func() error {
		_, err := session.Execute(ctx, &pb.DropNamespaceRequest{NamespaceName: "go-sdk", ExpectedId: id})
		return err
	})
	replacement := open("replacement")
	if _, err := replacement.Execute(ctx, &pb.CreateNamespaceRequest{NamespaceName: "go-sdk"}); err != nil {
		t.Fatal(err)
	}
	if result, err := session.RetryPending(ctx); err != nil || !result.GetReplayed() {
		t.Fatal(result, err)
	}
	newID := find()
	if newID <= id {
		t.Fatal("recreated namespace lost")
	}
	_, err := session.Execute(ctx, &pb.DropNamespaceRequest{NamespaceName: "go-sdk", ExpectedId: id})
	var engine *EngineError
	if !errors.As(err, &engine) || engine.Uncertain {
		t.Fatal("stale ID accepted", err)
	}
	if _, err = session.Execute(ctx, &pb.DropNamespaceRequest{NamespaceName: "go-sdk", ExpectedId: newID}); err != nil {
		t.Fatal(err)
	}
	results, err := client.MultiGet(ctx, "", [][]byte{[]byte("go-commit"), []byte("absent"), []byte("go-commit")})
	if err != nil || len(results.GetResults()) != 3 || results.Results[1].Outcome.Code != pb.ResultCode_RESULT_NOT_FOUND {
		t.Fatal(results, err)
	}
	scan, err := client.Scan(ctx, &pb.ScanRequest{Begin: []byte("go"), End: []byte("gp"), Limit: 16})
	if err != nil {
		t.Fatal(err)
	}
	count := 0
	for scan.Next() {
		count++
	}
	if !scan.Complete() || count != 2 {
		t.Fatal(scan.Err(), count)
	}
	if _, err = session.Execute(ctx, &pb.DeleteRangeRequest{Begin: []byte("go"), End: []byte("gp"), Policy: policy}); err != nil {
		t.Fatal(err)
	}
	if err = session.Close(ctx); err != nil {
		t.Fatal(err)
	}
}
