define void @room(i64 %used, i64 %size) {
entry:
  %left = call i64 @llvm.usub.sat.i64(i64 %size, i64 %used)
  %too_much = icmp ugt i64 %left, %size
  br i1 %too_much, label %bad1, label %underflow
underflow:
  %empty = icmp eq i64 %left, 0
  br i1 %empty, label %bad2, label %round
round:
  %bytes = and i64 %left, -8
  %loss = sub nuw i64 %left, %bytes
  %large = icmp ugt i64 %loss, 7
  br i1 %large, label %bad3, label %edge
edge:
  %last = icmp eq i64 %loss, 7
  br i1 %last, label %bad4, label %grow
grow:
  %capacity = call i64 @llvm.uadd.sat.i64(i64 %size, i64 %used)
  %shrank = icmp ult i64 %capacity, %size
  br i1 %shrank, label %bad5, label %overflow
overflow:
  %full = icmp eq i64 %capacity, -1
  br i1 %full, label %bad6, label %done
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
bad5:
  call void @rws.unproved.5()
  unreachable
bad6:
  call void @rws.unproved.6()
  unreachable
done:
  ret void
}
