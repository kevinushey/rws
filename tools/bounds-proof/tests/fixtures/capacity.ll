define void @capacity(i64 %rows, i64 %hash) {
entry:
  %positive = icmp ugt i64 %rows, 0
  call void @llvm.assume(i1 %positive)
  %limit = shl nuw i64 %rows, 1
  br label %loop
loop:
  %e = phi i32 [ 1, %entry ], [ %step, %loop ]
  %shift = zext i32 %e to i64
  %slots = shl i64 1, %shift
  %small = icmp ult i64 %slots, %limit
  %step = add i32 %e, 1
  br i1 %small, label %loop, label %after
after:
  %budget = shl nuw i64 %rows, 4
  %bytes = shl i64 4, %shift
  %large = icmp ugt i64 %bytes, %budget
  br i1 %large, label %bad1, label %probe
probe:
  %rest = sub i32 64, %e
  %by = zext i32 %rest to i64
  %slot = lshr i64 %hash, %by
  %outside = icmp uge i64 %slot, %slots
  br i1 %outside, label %bad2, label %edge
edge:
  %half = shl nuw i64 %rows, 3
  %tight = icmp ugt i64 %bytes, %half
  br i1 %tight, label %bad3, label %different
different:
  %off = sub i64 63, %shift
  %another = lshr i64 %hash, %off
  %wrong = icmp uge i64 %another, %slots
  br i1 %wrong, label %bad4, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
bad3:
  call void @rws.unproved.3()
  unreachable
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}
