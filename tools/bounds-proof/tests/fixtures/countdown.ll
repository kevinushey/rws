define void @last_row(i64 %rows, i64 %cols, i64 %first, i1 %repeat) {
entry:
  %nonempty = icmp ugt i64 %rows, 0
  call void @llvm.assume(i1 %nonempty)
  %inside = icmp ult i64 %first, %cols
  call void @llvm.assume(i1 %inside)
  %size = mul nuw i64 %rows, %cols
  %last = add i64 %rows, -1
  br label %loop
loop:
  %j = phi i64 [ %first, %entry ], [ %next, %step ]
  %column = mul i64 %j, %rows
  %index = add i64 %column, %last
  %outside = icmp uge i64 %index, %size
  br i1 %outside, label %bad, label %step
step:
  %next = add i64 %j, -1
  %more = icmp ne i64 %j, 0
  br i1 %more, label %loop, label %done
bad:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
