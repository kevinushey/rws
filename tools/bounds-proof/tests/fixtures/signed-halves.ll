; A signed division or shift of a number that is not negative.

define void @half(i32 noundef %x) {
entry:
  %small = icmp ult i32 %x, 42
  br i1 %small, label %at, label %done
at:
  %m = sdiv i32 %x, 2
  %in = icmp ult i32 %m, 21
  br i1 %in, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; half of -2 is -1, which as unsigned is more than -2
define void @negative(i32 noundef %x) {
entry:
  %m = sdiv i32 %x, 2
  %in = icmp ule i32 %m, %x
  br i1 %in, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; 41 by -2 is -20
define void @reversed(i32 noundef %x) {
entry:
  %small = icmp ult i32 %x, 42
  br i1 %small, label %at, label %done
at:
  %m = sdiv i32 %x, -2
  %in = icmp ult i32 %m, 21
  br i1 %in, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

define void @shifted(i64 noundef %x) {
entry:
  %small = icmp ult i64 %x, 4096
  br i1 %small, label %at, label %done
at:
  %m = ashr i64 %x, 3
  %in = icmp ult i64 %m, 512
  br i1 %in, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; a negative number stays negative, and nearer to 0
define void @arithmetic(i64 noundef %x) {
entry:
  %m = ashr i64 %x, 3
  %in = icmp ule i64 %m, %x
  br i1 %in, label %done, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
