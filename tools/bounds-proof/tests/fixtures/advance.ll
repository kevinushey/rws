define void @append(i64 %base, i64 %end, i64 %used, i64 %cap, i64 %newused, i64 %newcap) {
entry:
  %ok = icmp ule i64 %used, %cap
  call void @llvm.assume(i1 %ok)
  %left = sub i64 %cap, %used
  %small = icmp ult i64 %left, 10
  br i1 %small, label %grow, label %join
grow:
  %fits = icmp ule i64 %newused, %newcap
  call void @llvm.assume(i1 %fits)
  %available = sub i64 %newcap, %newused
  %room = icmp uge i64 %available, 10
  call void @llvm.assume(i1 %room)
  br label %join
join:
  %size = phi i64 [ %used, %entry ], [ %newused, %grow ]
  %capacity = phi i64 [ %cap, %entry ], [ %newcap, %grow ]
  %start = add nuw i64 %base, %size
  %advance = sub i64 %end, %start
  %bounded = icmp ule i64 %advance, 10
  call void @llvm.assume(i1 %bounded)
  %total = sub i64 %end, %base
  %large = icmp ugt i64 %total, %capacity
  br i1 %large, label %bad, label %done
bad:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
