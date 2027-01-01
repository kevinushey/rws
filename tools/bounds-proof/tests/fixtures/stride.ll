define void @stride(i64 %index, i64 %count, i1 %guarded) {
entry:
  %bytes = mul nuw i64 %count, 24
  %back = mul i64 %index, -24
  br i1 %guarded, label %guard, label %unguarded
guard:
  %inside = icmp ult i64 %index, %count
  br i1 %inside, label %safe, label %done
safe:
  %room = add i64 %back, %bytes
  %fits = icmp uge i64 %room, 24
  br i1 %fits, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
unguarded:
  %left = add i64 %bytes, %back
  %nowrap = icmp ule i64 %left, %bytes
  br i1 %nowrap, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
