define void @count(i64 %n, i1 %trial, i1 %active, i1 %new, i1 %use) {
entry:
  %small = icmp ult i64 %n, 65537
  call void @llvm.assume(i1 %small)
  br label %head
head:
  %extra0 = phi i32 [ 0, %entry ], [ %v0, %latch ]
  %extra1 = phi i32 [ 0, %entry ], [ %v1, %latch ]
  %row = phi i64 [ 0, %entry ], [ %next, %latch ]
  %count = phi i32 [ 0, %entry ], [ %after, %latch ]
  %end = icmp eq i64 %row, %n
  br i1 %end, label %done, label %body
body:
  %id = zext i32 %count to i64
  %over = icmp uge i64 %id, 65536
  br i1 %over, label %bad1, label %visit
visit:
  br i1 %trial, label %lookup, label %latch
lookup:
  br i1 %active, label %key, label %merge
key:
  br i1 %new, label %insert, label %join
insert:
  %increment = add i32 %count, 1
  br label %join
join:
  %chosen = phi i32 [ %increment, %insert ], [ %count, %key ]
  br label %merge
merge:
  %seen = phi i32 [ %chosen, %join ], [ %count, %lookup ]
  %keep = select i1 %use, i32 %seen, i32 %count
  br label %latch
latch:
  %after = phi i32 [ %keep, %merge ], [ %count, %visit ]
  %next = add nuw i64 %row, 1
  %v0 = select i1 %trial, i32 %after, i32 %extra0
  %v1 = select i1 %trial, i32 %after, i32 %extra1
  %test0 = icmp ne i32 %extra0, 5
  %ok0 = or i1 %test0, %trial
  call void @llvm.assume(i1 %ok0)
  %test1 = icmp ne i32 %extra1, 6
  %ok1 = or i1 %test1, %trial
  call void @llvm.assume(i1 %ok1)
  %test2 = icmp ne i32 %extra0, 7
  %ok2 = or i1 %test2, %trial
  call void @llvm.assume(i1 %ok2)
  %test3 = icmp ne i32 %extra1, 8
  %ok3 = or i1 %test3, %trial
  call void @llvm.assume(i1 %ok3)
  %test4 = icmp ne i32 %extra0, 9
  %ok4 = or i1 %test4, %trial
  call void @llvm.assume(i1 %ok4)
  br label %head
done:
  %total = zext i32 %count to i64
  %many = icmp ugt i64 %total, %n
  br i1 %many, label %bad2, label %finish
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
finish:
  ret void
}
