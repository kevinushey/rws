; A product divided by a constant, against a bound of one of its factors.

; i * (n - 8) / 8 <= n - 8 for i <= 8
define void @sample(i64 %n, i64 %i) {
entry:
  %long = icmp ugt i64 %n, 7
  call void @llvm.assume(i1 %long)
  %few = icmp ult i64 %i, 9
  call void @llvm.assume(i1 %few)
  %rest = add nsw i64 %n, -8
  %product = mul nuw nsw i64 %i, %rest
  %at = lshr i64 %product, 3
  %in = icmp ule i64 %at, %n
  %left = sub i64 %n, %at
  %room = icmp ugt i64 %left, 7
  %both = select i1 %in, i1 %room, i1 false
  br i1 %both, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; the same for i <= 9, which goes past the end
define void @ninth(i64 %n, i64 %i) {
entry:
  %long = icmp ugt i64 %n, 7
  call void @llvm.assume(i1 %long)
  %few = icmp ult i64 %i, 10
  call void @llvm.assume(i1 %few)
  %rest = add nsw i64 %n, -8
  %product = mul nuw nsw i64 %i, %rest
  %at = lshr i64 %product, 3
  %in = icmp ule i64 %at, %n
  %left = sub i64 %n, %at
  %room = icmp ugt i64 %left, 7
  %both = select i1 %in, i1 %room, i1 false
  br i1 %both, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; ((x >> 32) * (n - 2)) >> 32 < n - 2, whatever x is
define void @scaled(i64 %n, i64 %x) {
entry:
  %less = add i64 %n, -3
  %some = icmp ult i64 %less, 262142
  call void @llvm.assume(i1 %some)
  %pairs = add nsw i64 %n, -2
  %high = lshr i64 %x, 32
  %product = mul nsw i64 %high, %pairs
  %at = lshr i64 %product, 32
  %end = add i64 %at, 3
  %in = icmp ule i64 %end, %n
  br i1 %in, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; with one more bit of x, twice as far
define void @twice(i64 %n, i64 %x) {
entry:
  %less = add i64 %n, -3
  %some = icmp ult i64 %less, 262142
  call void @llvm.assume(i1 %some)
  %pairs = add nsw i64 %n, -2
  %high = lshr i64 %x, 31
  %product = mul nsw i64 %high, %pairs
  %at = lshr i64 %product, 32
  %end = add i64 %at, 3
  %in = icmp ule i64 %end, %n
  br i1 %in, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; a product that may wrap is less than the whole one, so the same holds
define void @wraps(i64 %n, i64 %i) {
entry:
  %few = icmp ult i64 %i, 32
  call void @llvm.assume(i1 %few)
  %product = mul i64 %i, %n
  %at = udiv i64 %product, 31
  %in = icmp ule i64 %at, %n
  br i1 %in, label %done, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}

; the quotient is not less than n where n may be 0
define void @none(i64 %n, i64 %i) {
entry:
  %few = icmp ult i64 %i, 31
  call void @llvm.assume(i1 %few)
  %product = mul i64 %i, %n
  %at = udiv i64 %product, 31
  %in = icmp ult i64 %at, %n
  br i1 %in, label %done, label %bad6
bad6:
  call void @rws.unproved.6()
  unreachable
done:
  ret void
}

; and is less where it is not
define void @some(i64 %n, i64 %i) {
entry:
  %few = icmp ult i64 %i, 31
  call void @llvm.assume(i1 %few)
  %any = icmp ne i64 %n, 0
  call void @llvm.assume(i1 %any)
  %product = mul i64 %i, %n
  %at = udiv i64 %product, 31
  %in = icmp ult i64 %at, %n
  br i1 %in, label %done, label %bad7
bad7:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}
