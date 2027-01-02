define void @kept(i64 %x) {
entry:
  %small = icmp ult i64 %x, 256
  br i1 %small, label %low, label %done
low:
  %one = or disjoint i64 %x, 1
  %masked = and i64 %one, 2305843009213693949
  %over = icmp ugt i64 %masked, 256
  br i1 %over, label %bad1, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

define void @dropped(i64 %x) {
entry:
  %two = or disjoint i64 %x, 2
  %masked = and i64 %two, 2305843009213693949
  %under = icmp ult i64 %masked, 2
  br i1 %under, label %bad2, label %done
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

define void @shared(i64 %x) {
entry:
  %is = icmp eq i64 %x, 1
  br i1 %is, label %one, label %done
one:
  %set = or i64 %x, 1
  %masked = and i64 %set, 2305843009213693949
  %under = icmp ult i64 %masked, 2
  br i1 %under, label %bad3, label %done
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

define void @together(i64 %x) {
entry:
  %fours = and i64 %x, 2305843009213693948
  %two = or disjoint i64 %x, 2
  %twos = and i64 %two, 2305843009213693950
  %under = icmp ult i64 %twos, %fours
  br i1 %under, label %bad4, label %next
bad4:
  call void @rws.unproved.4()
  unreachable
next:
  %more = add i64 %fours, 1
  %over = icmp ugt i64 %twos, %more
  br i1 %over, label %bad5, label %done
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
