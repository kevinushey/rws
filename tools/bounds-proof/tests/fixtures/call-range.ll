define void @call_range(i64 %n, ptr %fn) {
entry:
  %costly = tail call zeroext i1 @costly(i64 noundef range(i64 1024, 2048) %n)
  br i1 %costly, label %check, label %bad1
check:
  %width = call noundef range(i64 0, 33) i64 %fn(i64 range(i64 1024, 2048) %n)
  %large = icmp ugt i64 %width, 32
  br i1 %large, label %bad2, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}
