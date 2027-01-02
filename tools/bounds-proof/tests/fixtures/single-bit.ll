; A number with one bit set is two to the count of its trailing zeros.

define void @width(i32 %x) {
entry:
  %bits = tail call range(i32 0, 33) i32 @llvm.ctpop.i32(i32 %x)
  %one = icmp eq i32 %bits, 1
  br i1 %one, label %single, label %done
single:
  %place = tail call range(i32 0, 33) i32 @llvm.cttz.i32(i32 range(i32 1, 0) %x, i1 true)
  switch i32 %place, label %done [
    i32 0, label %done
    i32 3, label %eight
  ]
eight:
  %is = icmp eq i32 %x, 8
  br i1 %is, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; any number of bits: 24 has three trailing zeros too
define void @several(i32 %x) {
entry:
  %some = icmp ne i32 %x, 0
  br i1 %some, label %single, label %done
single:
  %place = tail call range(i32 0, 33) i32 @llvm.cttz.i32(i32 range(i32 1, 0) %x, i1 true)
  switch i32 %place, label %done [
    i32 0, label %done
    i32 3, label %eight
  ]
eight:
  %is = icmp eq i32 %x, 8
  br i1 %is, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; the one bit is of another number
define void @other(i32 %x, i32 %y) {
entry:
  %bits = tail call range(i32 0, 33) i32 @llvm.ctpop.i32(i32 %y)
  %one = icmp eq i32 %bits, 1
  br i1 %one, label %single, label %done
single:
  %place = tail call range(i32 0, 33) i32 @llvm.cttz.i32(i32 %x, i1 false)
  %third = icmp eq i32 %place, 3
  br i1 %third, label %eight, label %done
eight:
  %is = icmp eq i32 %x, 8
  br i1 %is, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; through a comparison, and used as a bound
define void @compared(i64 %x, i64 %n) {
entry:
  %bits = tail call range(i64 0, 65) i64 @llvm.ctpop.i64(i64 %x)
  %one = icmp eq i64 %bits, 1
  %place = tail call range(i64 0, 65) i64 @llvm.cttz.i64(i64 %x, i1 false)
  %second = icmp eq i64 %place, 2
  %both = select i1 %one, i1 %second, i1 false
  br i1 %both, label %four, label %done
four:
  %few = icmp ult i64 %n, 100
  br i1 %few, label %scaled, label %done
scaled:
  %bytes = mul i64 %n, %x
  %in = icmp ult i64 %bytes, 397
  br i1 %in, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; two bits
define void @pair(i64 %x, i64 %n) {
entry:
  %bits = tail call range(i64 0, 65) i64 @llvm.ctpop.i64(i64 %x)
  %two = icmp eq i64 %bits, 2
  %place = tail call range(i64 0, 65) i64 @llvm.cttz.i64(i64 %x, i1 false)
  %second = icmp eq i64 %place, 2
  %both = select i1 %two, i1 %second, i1 false
  br i1 %both, label %four, label %done
four:
  %few = icmp ult i64 %n, 100
  br i1 %few, label %scaled, label %done
scaled:
  %bytes = mul i64 %n, %x
  %in = icmp ult i64 %bytes, 397
  br i1 %in, label %done, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
