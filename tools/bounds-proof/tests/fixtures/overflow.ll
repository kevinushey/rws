; What clang makes of a test such as n > SIZE_MAX / width: the product,
; and whether it came to more than 64 bits hold.

define void @fits(i64 %n, i64 %width) {
entry:
  %few = icmp ule i64 %n, 4503599627370496
  br i1 %few, label %narrow, label %done
narrow:
  %small = icmp ule i64 %width, 16
  br i1 %small, label %test, label %done
test:
  %both = tail call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 %width)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %bad1, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; a width of any size
define void @wide(i64 %n, i64 %width) {
entry:
  %few = icmp ule i64 %n, 4503599627370496
  br i1 %few, label %test, label %done
test:
  %both = tail call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 %width)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %bad2, label %done
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; where it did not wrap, the product is the product
define void @product(i64 %n, i64 %width, i64 %room) {
entry:
  %both = tail call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 %width)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %done, label %exact
exact:
  %size = extractvalue { i64, i1 } %both, 0
  %enough = icmp ule i64 %size, %room
  br i1 %enough, label %some, label %done
some:
  %one = icmp ugt i64 %width, 0
  br i1 %one, label %test, label %done
test:
  %within = icmp ule i64 %n, %room
  br i1 %within, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; where it wrapped, the product is what is left of it
define void @lost(i64 %n, i64 %width, i64 %room) {
entry:
  %both = tail call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 %width)
  %size = extractvalue { i64, i1 } %both, 0
  %enough = icmp ule i64 %size, %room
  br i1 %enough, label %some, label %done
some:
  %one = icmp ugt i64 %width, 0
  br i1 %one, label %test, label %done
test:
  %within = icmp ule i64 %n, %room
  br i1 %within, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

define void @sum(i64 %a, i64 %b) {
entry:
  %low = icmp ule i64 %a, 9223372036854775808
  br i1 %low, label %other, label %done
other:
  %less = icmp ult i64 %b, 9223372036854775808
  br i1 %less, label %test, label %done
test:
  %both = tail call { i64, i1 } @llvm.uadd.with.overflow.i64(i64 %a, i64 %b)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %bad5, label %done
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}

; two halves come to one more than 64 bits hold
define void @halves(i64 %a, i64 %b) {
entry:
  %low = icmp ule i64 %a, 9223372036854775808
  br i1 %low, label %other, label %done
other:
  %less = icmp ule i64 %b, 9223372036854775808
  br i1 %less, label %test, label %done
test:
  %both = tail call { i64, i1 } @llvm.uadd.with.overflow.i64(i64 %a, i64 %b)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %bad6, label %done
bad6:
  call void @rws.unproved.6()
  unreachable
done:
  ret void
}

; where it wrapped, it came to more than 64 bits hold
define void @more(i64 %n, i64 %width) {
entry:
  %both = tail call { i64, i1 } @llvm.umul.with.overflow.i64(i64 %n, i64 %width)
  %wrapped = extractvalue { i64, i1 } %both, 1
  br i1 %wrapped, label %test, label %done
test:
  %some = icmp ugt i64 %n, 1
  br i1 %some, label %done, label %bad7
bad7:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}
