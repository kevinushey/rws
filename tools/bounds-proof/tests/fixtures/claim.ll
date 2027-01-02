define void @walk(i64 %room, i64 %first, i64 %any, i1 %pop) {
entry:
  %some = icmp ne i64 %first, 0
  call void @llvm.assume(i1 %some)
  br label %head
head:
  %depth = phi i64 [ 0, %entry ], [ %next, %latch ]
  %push = phi i64 [ %first, %entry ], [ %pushed, %latch ]
  %empty = icmp eq i64 %depth, 0
  %idle = icmp eq i64 %push, 0
  %neither = and i1 %idle, %empty
  br i1 %neither, label %bad1, label %claimed
claimed:
  br i1 %idle, label %top, label %grow
grow:
  %full = icmp eq i64 %depth, %room
  br i1 %full, label %done, label %store
store:
  %more = add nuw i64 %depth, 1
  br label %top
top:
  %now = phi i64 [ %more, %store ], [ %depth, %claimed ]
  %none = icmp eq i64 %now, 0
  br i1 %none, label %bad2, label %use
use:
  %less = add i64 %now, -1
  br i1 %pop, label %drop, label %latch
drop:
  %last = icmp eq i64 %less, 0
  br i1 %last, label %done, label %latch
latch:
  %next = phi i64 [ %less, %drop ], [ %now, %use ]
  %pushed = phi i64 [ 0, %drop ], [ %any, %use ]
  br label %head
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}
