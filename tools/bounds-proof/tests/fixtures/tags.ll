define void @tags(i32 %tag, i64 %size) {
entry:
  %rotated = add i32 %tag, -16
  %outside = icmp ult i32 %rotated, -2
  %fits = icmp uge i64 %size, 4
  %ok = or i1 %outside, %fits
  call void @llvm.assume(i1 %ok)
  %pair = and i32 %tag, -2
  %columns = icmp eq i32 %pair, 14
  br i1 %columns, label %inside, label %other
inside:
  %short = icmp ult i64 %size, 4
  br i1 %short, label %impossible, label %done
impossible:
  call void @rws.unproved.2()
  unreachable
other:
  %below = icmp eq i32 %tag, 13
  br i1 %below, label %lo, label %above
lo:
  br i1 %fits, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
above:
  %after = icmp eq i32 %tag, 16
  br i1 %after, label %hi, label %done
hi:
  br i1 %fits, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}
