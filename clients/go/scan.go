package axiom

import (
	"context"
	"io"

	pb "github.com/Virtue-innovations/axiom-cpp/clients/go/protocol"
	"google.golang.org/grpc"
	"google.golang.org/protobuf/proto"
)

// Scan owns its stream until exhausted or closed. Next, Record, Err, Summary
// and Close are for one goroutine, like a database cursor. Cancel the supplied
// context to interrupt a blocked Next from another goroutine.
type Scan struct {
	stream           grpc.ClientStream
	cancel           context.CancelFunc
	release          func()
	limit, rows      uint64
	budget, received int
	record           *pb.Record
	summary          *pb.ScanSummary
	err              error
	complete, closed bool
}

func (c *Client) startScan(ctx context.Context, method string, request proto.Message, limit uint64, release func()) (*Scan, error) {
	if limit == 0 {
		return nil, ErrIncompleteScan
	}
	if err := c.request(request); err != nil {
		return nil, err
	}
	call, cancel := context.WithTimeout(ctx, c.limits.Timeout)
	stream, err := c.conn.NewStream(call, &grpc.StreamDesc{ServerStreams: true}, "/axiom.rpc.v1.Axiom/"+method,
		grpc.MaxCallSendMsgSize(c.limits.MaxRequestBytes), grpc.MaxCallRecvMsgSize(c.limits.MaxResponseBytes))
	if err != nil {
		cancel()
		return nil, err
	}
	if err = stream.SendMsg(request); err != nil {
		cancel()
		return nil, err
	}
	if err = stream.CloseSend(); err != nil {
		cancel()
		return nil, err
	}
	return &Scan{stream: stream, cancel: cancel, release: release, limit: limit, budget: c.limits.MaxResponseBytes}, nil
}

// Nil bounds are unbounded; non-nil empty slices represent the empty key.
func (c *Client) Scan(ctx context.Context, request *pb.ScanRequest) (*Scan, error) {
	if request == nil {
		return nil, ErrIncompleteScan
	}
	return c.startScan(ctx, "Scan", proto.Clone(request), request.Limit, nil)
}
func (s *Scan) finish() {
	if !s.closed {
		s.closed = true
		s.cancel()
		if s.release != nil {
			s.release()
			s.release = nil
		}
	}
}
func (s *Scan) fail(err error) bool { s.err = err; s.finish(); return false }
func (s *Scan) Next() bool {
	if s.closed {
		return false
	}
	s.record = nil
	for {
		item := new(pb.ScanItem)
		err := s.stream.RecvMsg(item)
		if err == io.EOF {
			if s.summary == nil {
				return s.fail(ErrIncompleteScan)
			}
			s.complete = true
			s.finish()
			return false
		}
		if err != nil {
			return s.fail(err)
		}
		size := proto.Size(item)
		if size > s.budget-s.received || s.summary != nil {
			return s.fail(ErrIncompleteScan)
		}
		s.received += size
		switch value := item.Item.(type) {
		case *pb.ScanItem_Record:
			if value.Record == nil || s.rows == s.limit {
				return s.fail(ErrIncompleteScan)
			}
			s.rows++
			s.record = value.Record
			return true
		case *pb.ScanItem_Summary:
			if value.Summary == nil {
				return s.fail(ErrIncompleteScan)
			}
			if err := outcome(value.Summary.Outcome); err != nil {
				return s.fail(err)
			}
			if value.Summary.Rows != s.rows {
				return s.fail(ErrIncompleteScan)
			}
			s.summary = value.Summary
			// Read the transport terminator before reporting completion.
		default:
			return s.fail(ErrIncompleteScan)
		}
	}
}
func (s *Scan) Record() *pb.Record { return s.record }
func (s *Scan) Err() error         { return s.err }
func (s *Scan) Complete() bool     { return s.complete }
func (s *Scan) Summary() (*pb.ScanSummary, error) {
	if !s.complete {
		return nil, ErrIncompleteScan
	}
	return proto.Clone(s.summary).(*pb.ScanSummary), nil
}
func (s *Scan) Close() {
	if !s.closed {
		s.fail(ErrIncompleteScan)
	}
}
