define void @guards(ptr %file, i8 %mode, i64 %n, i64 %capacity) {
entry:
  %none = icmp eq ptr %file, null
  %masked = and i8 %mode, 1
  %clear = icmp eq i8 %masked, 0
  %plain = and i1 %none, %clear
  %fits = icmp ule i64 %n, %capacity
  %allowed = or i1 %fits, %plain
  call void @llvm.assume(i1 %allowed)
  br label %test
test:
  %present = xor i1 %none, true
  %flag = trunc i8 %mode to i1
  %streams = or i1 %present, %flag
  br i1 %streams, label %check, label %other
check:
  br i1 %fits, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
other:
  %second = and i8 %mode, 2
  %set = icmp ne i8 %second, 0
  br i1 %set, label %othercheck, label %done
othercheck:
  br i1 %fits, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
