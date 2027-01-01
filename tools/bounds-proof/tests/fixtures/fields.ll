define void @fields(i64 %x, i64 %y, i32 %f, i32 %g, i64 %n) {
entry:
  %small = icmp ult i64 %x, 256
  br i1 %small, label %low, label %next1
low:
  %high = and i64 %x, 2305843009213693696
  %none = icmp eq i64 %high, 0
  br i1 %none, label %next1, label %bad1
next1:
  %nearly = icmp ult i64 %x, 257
  br i1 %nearly, label %low2, label %next2
low2:
  %high2 = and i64 %x, 2305843009213693696
  %none2 = icmp eq i64 %high2, 0
  br i1 %none2, label %next2, label %bad2
next2:
  %bounded = icmp ult i64 %y, 2305843009213693952
  %part = and i64 %y, 2305843009213693696
  %clear = icmp eq i64 %part, 0
  %both = and i1 %bounded, %clear
  br i1 %both, label %index, label %next3
index:
  %fits = icmp ult i64 %y, 256
  br i1 %fits, label %next3, label %bad3
next3:
  br i1 %clear, label %index2, label %next4
index2:
  %fits2 = icmp ult i64 %y, 256
  br i1 %fits2, label %next4, label %bad4
next4:
  %pair = and i32 %f, 10
  %only = icmp eq i32 %pair, 8
  br i1 %only, label %done, label %flags
flags:
  %eight = and i32 %f, 8
  %has = icmp ne i32 %eight, 0
  br i1 %has, label %scaled, label %next5
scaled:
  %two = and i32 %f, 2
  %lacks = icmp eq i32 %two, 0
  br i1 %lacks, label %bad5, label %next5
next5:
  %other = and i32 %g, 12
  %only2 = icmp eq i32 %other, 8
  br i1 %only2, label %done, label %flags2
flags2:
  %eight2 = and i32 %g, 8
  %has2 = icmp ne i32 %eight2, 0
  br i1 %has2, label %scaled2, label %next6
scaled2:
  %two2 = and i32 %g, 2
  %lacks2 = icmp eq i32 %two2, 0
  br i1 %lacks2, label %bad6, label %next6
next6:
  %bytes = lshr i64 %n, 3
  %aligned = and i64 %bytes, -8
  %words = lshr i64 %n, 6
  %eights = shl i64 %words, 3
  %same = icmp eq i64 %aligned, %eights
  br i1 %same, label %next7, label %bad7
next7:
  %halves = lshr i64 %n, 5
  %fours = shl i64 %halves, 3
  %same2 = icmp eq i64 %aligned, %fours
  br i1 %same2, label %next8, label %bad8
next8:
  %byte = trunc i32 %f to i8
  %bit = and i8 %byte, 2
  %wide = zext i8 %bit to i32
  %same3 = icmp eq i32 %wide, %two
  br i1 %same3, label %next9, label %bad9
next9:
  %up = lshr i32 %f, 1
  %byte2 = trunc i32 %up to i8
  %bit2 = and i8 %byte2, 2
  %wide2 = zext i8 %bit2 to i32
  %same4 = icmp eq i32 %wide2, %two
  br i1 %same4, label %done, label %bad10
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
bad7:
  call void @rws.unproved.7()
  unreachable
bad8:
  call void @rws.unproved.8()
  unreachable
bad9:
  call void @rws.unproved.9()
  unreachable
bad10:
  call void @rws.unproved.10()
  unreachable
done:
  ret void
}
