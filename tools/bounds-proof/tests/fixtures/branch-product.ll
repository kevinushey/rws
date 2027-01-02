define void @check(i64 %x) {
entry:
  %a = icmp ne i64 %x, 0
  %b = and i1 %a, %a
  %c = and i1 %b, %b
  %d = and i1 %c, %c
  %e = and i1 %d, %d
  br i1 %e, label %fail, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
