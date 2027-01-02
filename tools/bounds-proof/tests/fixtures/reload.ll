; A helper leaves the pointer and the first field of its object alone.
; The two reads after the call are then from the same address.
define void @reload(ptr %where, ptr %other) {
entry:
  %before = load ptr, ptr %where
  %n = load i64, ptr %before
  %fits = icmp ult i64 %n, 8
  br i1 %fits, label %run, label %done
run:
  call void @quiet(ptr %where)
  %saved = load i64, ptr %before
  %kept = icmp eq i64 %saved, %n
  call void @llvm.assume(i1 %kept)
  %after = load ptr, ptr %where
  %same = icmp eq ptr %after, %before
  call void @llvm.assume(i1 %same)
  %value = load i64, ptr %after
  %small = icmp ult i64 %value, 8
  br i1 %small, label %done, label %bad
bad:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
