define void @turns(i64 %n) {
entry:
  br label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %step ]
  %m = and i64 %i, 1152921504606846720
  %in = icmp eq i64 %m, 0
  br i1 %in, label %body, label %after
body:
  %big = icmp ugt i64 %i, 255
  br i1 %big, label %bad1, label %step
step:
  %next = add i64 %i, 1
  %again = and i64 %next, 1152921504606846720
  %out = icmp ne i64 %again, 0
  br i1 %out, label %bad2, label %loop
after:
  %small = icmp ult i64 %i, 256
  br i1 %small, label %bad3, label %done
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
