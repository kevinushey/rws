; Clang can leave two copies of the same remainder after checking the shape.
define void @dimensions(i64 %n, i64 %rows, i64 %cols) {
entry:
  %first = urem i64 %n, %rows
  %whole = icmp eq i64 %first, 0
  call void @llvm.assume(i1 %whole)
  %second = urem i64 %n, %rows
  %same = icmp eq i64 %second, 0
  br i1 %same, label %other, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
other:
  %third = urem i64 %n, %cols
  %different = icmp eq i64 %third, 0
  br i1 %different, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

define void @pointers(ptr %a, ptr %b) {
entry:
  call void @llvm.assume(i1 true) [ "nonnull"(ptr %a) ]
  %null = icmp eq ptr %a, null
  br i1 %null, label %bad3, label %other
bad3:
  call void @rws.unproved.3()
  unreachable
other:
  %another = icmp eq ptr %b, null
  br i1 %another, label %bad4, label %done
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

define void @slots(i64 %bits, i64 %more) {
entry:
  %count = shl nuw i64 1, %bits
  %bytes = shl nuw i64 16, %bits
  %room = lshr exact i64 %bytes, 4
  %fits = icmp eq i64 %room, %count
  br i1 %fits, label %other, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
other:
  %otherbytes = shl nuw i64 16, %more
  %otherroom = lshr exact i64 %otherbytes, 4
  %different = icmp eq i64 %otherroom, %count
  br i1 %different, label %done, label %bad6
bad6:
  call void @rws.unproved.6()
  unreachable
done:
  ret void
}

; A choice of two adjacent shifts scales the element count by 4 or 8.
define void @width(i64 %n, i1 %wide) {
entry:
  %bits = select i1 %wide, i64 3, i64 2
  %bytes = shl nuw i64 %n, %bits
  %units = sub nuw i64 %bits, 1
  %count = mul nuw i64 %n, %units
  %expected = shl nuw i64 %count, 2
  %fits = icmp eq i64 %bytes, %expected
  br i1 %fits, label %done, label %bad7
bad7:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}

define void @nodes(i64 %n, i64 %m, i64 %k, i64 %j) {
entry:
  %ordered = icmp ule i64 %m, %n
  call void @llvm.assume(i1 %ordered)
  %total = lshr i64 %n, %k
  %rounded = shl i64 %total, %k
  %down = icmp ule i64 %rounded, %n
  br i1 %down, label %more, label %bad8
bad8:
  call void @rws.unproved.8()
  unreachable
more:
  %used = lshr i64 %m, %k
  %fits = icmp ule i64 %used, %total
  br i1 %fits, label %other, label %bad9
bad9:
  call void @rws.unproved.9()
  unreachable
other:
  %wrong = shl i64 %total, %j
  %also = icmp ule i64 %wrong, %n
  br i1 %also, label %different, label %bad10
bad10:
  call void @rws.unproved.10()
  unreachable
different:
  %another = lshr i64 %m, %j
  %less = icmp ule i64 %another, %total
  br i1 %less, label %done, label %bad11
bad11:
  call void @rws.unproved.11()
  unreachable
done:
  ret void
}

define void @bitmap(i64 %n) {
entry:
  %small = icmp ult i64 %n, 2097152
  call void @llvm.assume(i1 %small)
  %bytes = lshr i64 %n, 3
  %bits = shl nuw i64 %bytes, 3
  %rounded = and i64 %n, 2097144
  %same = icmp eq i64 %rounded, %bits
  br i1 %same, label %done, label %bad12
bad12:
  call void @rws.unproved.12()
  unreachable
done:
  ret void
}
