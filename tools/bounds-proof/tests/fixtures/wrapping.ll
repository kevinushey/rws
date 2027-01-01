define void @scaled(i8 %n) {
entry:
  %bytes = shl i8 %n, 3
  %have = zext i8 %bytes to i64
  %rows = zext i8 %n to i64
  %full = shl nuw i64 %rows, 3
  %above = icmp ugt i64 %have, %full
  br i1 %above, label %bad1, label %wrap
wrap:
  %below = icmp ult i64 %have, %full
  br i1 %below, label %bad2, label %equal
equal:
  %same = icmp eq i64 %have, %full
  br i1 %same, label %bad3, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}
