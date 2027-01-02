define void @digits(i64 %start, i1 %pad) {
entry:
  %short = icmp ult i64 %start, 1000
  call void @llvm.assume(i1 %short)
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %step ]
  %value = phi i64 [ %start, %entry ], [ %rest, %step ]
  %last = icmp uge i64 %i, 2
  %large = icmp uge i64 %value, 10
  %bad = and i1 %last, %large
  br i1 %bad, label %fail, label %step
step:
  %digit = freeze i64 %value
  %div = udiv i64 %digit, 10
  %rest = select i1 %pad, i64 0, i64 %div
  %next = add nuw i64 %i, 1
  %more = icmp ult i64 %next, 4
  br i1 %more, label %loop, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
