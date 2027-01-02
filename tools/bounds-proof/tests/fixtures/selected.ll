define void @selected(i32 %levels, ptr %parts, i8 %i, i1 %take) {
entry:
  %empty = icmp eq ptr %parts, null
  %positive = icmp ne i32 %levels, 0
  %valid = or i1 %empty, %positive
  call void @llvm.assume(i1 %valid)
  %previous = add i32 %levels, -1
  %known = select i1 %empty, i32 %levels, i32 %previous
  %above = icmp ugt i32 %known, %levels
  br i1 %above, label %bad1, label %step
step:
  %nonzero = icmp ugt i8 %i, 0
  %less = sub i8 %i, 1
  %bounded = select i1 %nonzero, i8 %less, i8 %i
  %more = icmp ugt i8 %bounded, %i
  br i1 %more, label %bad2, label %unsafe
unsafe:
  %unbounded = select i1 %take, i8 %less, i8 %i
  %wrap = icmp ugt i8 %unbounded, %i
  br i1 %wrap, label %bad3, label %other
other:
  %different = select i1 %take, i32 %levels, i32 %previous
  %over = icmp ugt i32 %different, %levels
  br i1 %over, label %bad4, label %done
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
