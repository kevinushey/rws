; Signed minimums and maximums, and parameters that are in a range.

; chunks of 65536 rows at most, of n rows that a range says are not negative
define void @chunks(i64 noundef range(i64 0, 4503599627370497) %n) {
entry:
  %some = icmp ne i64 %n, 0
  br i1 %some, label %head, label %done
head:
  %start = phi i64 [ 0, %entry ], [ %next, %ok ]
  %left = sub i64 %n, %start
  %rows = call i64 @llvm.smin.i64(i64 %left, i64 65536)
  %bytes = shl i64 %rows, 2
  %in = icmp ult i64 %bytes, 262145
  br i1 %in, label %ok, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
ok:
  %next = add i64 %rows, %start
  %more = icmp slt i64 %next, %n
  br i1 %more, label %head, label %done
done:
  ret void
}

; a range alone makes a value outside it poison, which can be passed
define void @poison(i64 range(i64 0, 4503599627370497) %n) {
entry:
  %some = icmp ne i64 %n, 0
  br i1 %some, label %head, label %done
head:
  %start = phi i64 [ 0, %entry ], [ %next, %ok ]
  %left = sub i64 %n, %start
  %rows = call i64 @llvm.smin.i64(i64 %left, i64 65536)
  %bytes = shl i64 %rows, 2
  %in = icmp ult i64 %bytes, 262145
  br i1 %in, label %ok, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
ok:
  %next = add i64 %rows, %start
  %more = icmp slt i64 %next, %n
  br i1 %more, label %head, label %done
done:
  ret void
}

; a range from -1 has the largest number in it
define void @wraps(i64 noundef range(i64 -1, 4503599627370497) %n) {
entry:
  %in = icmp ult i64 %n, 4503599627370497
  br i1 %in, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; the minimum of a negative number and a constant is the negative number
define void @negative(i64 %left) {
entry:
  %rows = call i64 @llvm.smin.i64(i64 %left, i64 65536)
  %in = icmp ult i64 %rows, 65537
  br i1 %in, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; but never more than the number
define void @least(i64 %left) {
entry:
  %rows = call i64 @llvm.smin.i64(i64 %left, i64 65536)
  %in = icmp ule i64 %rows, %left
  br i1 %in, label %done, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}

; a maximum with a constant is at least the constant, and not negative
define void @most(i64 %n) {
entry:
  %count = call i64 @llvm.smax.i64(i64 %n, i64 1)
  %less = add i64 %count, -1
  %in = icmp ult i64 %less, 9223372036854775807
  br i1 %in, label %done, label %bad6
bad6:
  call void @rws.unproved.6()
  unreachable
done:
  ret void
}

; a maximum of a negative number and another is the other
define void @either(i64 %x, i64 %y) {
entry:
  %count = call i64 @llvm.smax.i64(i64 %x, i64 %y)
  %in = icmp uge i64 %count, %x
  br i1 %in, label %done, label %bad7
bad7:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}

; of two numbers of 32 bits, widened, the minimum is one of them
define void @narrow(i32 %a, i32 %b) {
entry:
  %x = zext i32 %a to i64
  %y = zext i32 %b to i64
  %fifth = icmp ugt i64 %x, 4
  %sixth = icmp ugt i64 %y, 5
  %both = and i1 %fifth, %sixth
  br i1 %both, label %larger, label %done
larger:
  %least = call i64 @llvm.smin.i64(i64 %x, i64 %y)
  %most = call i64 @llvm.smax.i64(i64 %x, i64 %y)
  %low = icmp ugt i64 %least, 4
  %high = icmp uge i64 %most, %y
  %in = and i1 %low, %high
  br i1 %in, label %done, label %bad8
bad8:
  call void @rws.unproved.8()
  unreachable
done:
  ret void
}

; and not of two numbers of 64 bits
define void @wide(i64 %x, i64 %y) {
entry:
  %fifth = icmp ugt i64 %x, 4
  %sixth = icmp ugt i64 %y, 5
  %both = and i1 %fifth, %sixth
  br i1 %both, label %larger, label %done
larger:
  %least = call i64 @llvm.smin.i64(i64 %x, i64 %y)
  %most = call i64 @llvm.smax.i64(i64 %x, i64 %y)
  %low = icmp ugt i64 %least, 4
  %high = icmp uge i64 %most, %y
  %in = and i1 %low, %high
  br i1 %in, label %done, label %bad9
bad9:
  call void @rws.unproved.9()
  unreachable
done:
  ret void
}

; a parameter of 32 bits is below two to the 32, so the records left
; of it, of 104 bytes each, do not wrap
define void @records(i32 %kept, i32 %i) {
entry:
  %within = icmp ult i32 %i, %kept
  br i1 %within, label %at, label %done
at:
  %all = zext i32 %kept to i64
  %here = zext i32 %i to i64
  %left = sub nsw i64 %all, %here
  %bytes = mul nsw i64 %left, 104
  %in = icmp ugt i64 %bytes, 103
  br i1 %in, label %done, label %bad10
bad10:
  call void @rws.unproved.10()
  unreachable
done:
  ret void
}

; of 64 bits, they do: 2^61 records left are 0 bytes
define void @many(i64 %kept, i64 %i) {
entry:
  %within = icmp ult i64 %i, %kept
  br i1 %within, label %at, label %done
at:
  %left = sub nuw i64 %kept, %i
  %bytes = mul i64 %left, 104
  %in = icmp ugt i64 %bytes, 103
  br i1 %in, label %done, label %bad11
bad11:
  call void @rws.unproved.11()
  unreachable
done:
  ret void
}
