define void @alternatives(i64 %x, i1 %other) {
entry:
  %two = icmp uge i64 %x, 2
  call void @llvm.assume(i1 %two)
  %zero = icmp eq i64 %x, 0
  %one = icmp eq i64 %x, 1
  %small = or i1 %zero, %one
  call void @llvm.assume(i1 %small)
  br i1 %other, label %fail, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
