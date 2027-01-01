define void @slot(i64 %value, i64 %shift, i64 %other) {
entry:
  %mask = lshr i64 -1, %shift
  %slot = lshr i64 %value, %shift
  %past = icmp ugt i64 %slot, %mask
  br i1 %past, label %bad1, label %edge
edge:
  %last = icmp eq i64 %slot, %mask
  br i1 %last, label %bad2, label %different
different:
  %next = lshr i64 %value, %other
  %larger = icmp ugt i64 %next, %mask
  br i1 %larger, label %bad3, label %smaller
smaller:
  %partial = lshr i64 127, %shift
  %above = icmp ugt i64 %slot, %partial
  br i1 %above, label %bad4, label %done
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
