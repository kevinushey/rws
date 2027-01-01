define void @crowded(i64 %n) {
entry:
  br label %head
head:
  %c0 = phi i64 [ 1, %entry ], [ %d0, %latch ]
  %c1 = phi i64 [ 2, %entry ], [ %d1, %latch ]
  %c2 = phi i64 [ 3, %entry ], [ %d2, %latch ]
  %c3 = phi i64 [ 4, %entry ], [ %d3, %latch ]
  %c4 = phi i64 [ 5, %entry ], [ %d4, %latch ]
  %c5 = phi i64 [ 6, %entry ], [ %d5, %latch ]
  %c6 = phi i64 [ 7, %entry ], [ %d6, %latch ]
  %c7 = phi i64 [ 8, %entry ], [ %d7, %latch ]
  %c8 = phi i64 [ 9, %entry ], [ %d8, %latch ]
  %c9 = phi i64 [ 10, %entry ], [ %d9, %latch ]
  %c10 = phi i64 [ 11, %entry ], [ %d10, %latch ]
  %c11 = phi i64 [ 12, %entry ], [ %d11, %latch ]
  %k = phi i64 [ 0, %entry ], [ %after, %latch ]
  %end = icmp eq i64 %c0, %n
  br i1 %end, label %done, label %body
body:
  %room = icmp ult i64 %k, %n
  br i1 %room, label %grow, label %latch
grow:
  %more = add i64 %k, 1
  br label %latch
latch:
  %after = phi i64 [ %more, %grow ], [ %k, %body ]
  %d0 = add i64 %c0, 1
  %d1 = add i64 %c1, 2
  %d2 = add i64 %c2, 3
  %d3 = add i64 %c3, 4
  %d4 = add i64 %c4, 5
  %d5 = add i64 %c5, 6
  %d6 = add i64 %c6, 7
  %d7 = add i64 %c7, 8
  %d8 = add i64 %c8, 9
  %d9 = add i64 %c9, 10
  %d10 = add i64 %c10, 11
  %d11 = add i64 %c11, 12
  br label %head
done:
  %over = icmp ugt i64 %k, %n
  br i1 %over, label %bad, label %finish
bad:
  call void @rws.unproved.1()
  unreachable
finish:
  ret void
}
