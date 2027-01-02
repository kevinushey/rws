; Shifts and masks of a count rounded up, and the whole numbers that rows leave for a register.

; i < (rows + 7) & -8 gives i >> 3 < (rows + 7) >> 3
define void @bitmap(i64 %rows, i64 %limit, ptr %p) {
entry:
  %up = add i64 %rows, 7
  %bytes = lshr i64 %up, 3
  %bits = and i64 %up, -8
  %none = icmp eq i64 %bits, 0
  br i1 %none, label %done, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %step ]
  %count = phi i64 [ 0, %entry ], [ %count.1, %step ]
  %byte = lshr i64 %i, 3
  %in = icmp samesign ugt i64 %bytes, %byte
  br i1 %in, label %ok, label %bad1
ok:
  %q = getelementptr inbounds nuw i8, ptr %p, i64 %byte
  %v = load i8, ptr %q, align 1
  %set = icmp eq i8 %v, 0
  br i1 %set, label %step, label %take
take:
  %more = icmp ult i64 %count, %limit
  br i1 %more, label %add, label %done
add:
  %count.next = add nuw nsw i64 %count, 1
  br label %step
step:
  %count.1 = phi i64 [ %count.next, %add ], [ %count, %ok ]
  %next = add nuw nsw i64 %i, 1
  %again = icmp ult i64 %next, %bits
  br i1 %again, label %loop, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; half as many bytes
define void @half(i64 %rows, i64 %limit, ptr %p) {
entry:
  %up = add i64 %rows, 7
  %bytes = lshr i64 %up, 4
  %bits = and i64 %up, -8
  %none = icmp eq i64 %bits, 0
  br i1 %none, label %done, label %loop
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %step ]
  %count = phi i64 [ 0, %entry ], [ %count.1, %step ]
  %byte = lshr i64 %i, 3
  %in = icmp samesign ugt i64 %bytes, %byte
  br i1 %in, label %ok, label %bad1
ok:
  %q = getelementptr inbounds nuw i8, ptr %p, i64 %byte
  %v = load i8, ptr %q, align 1
  %set = icmp eq i8 %v, 0
  br i1 %set, label %step, label %take
take:
  %more = icmp ult i64 %count, %limit
  br i1 %more, label %add, label %done
add:
  %count.next = add nuw nsw i64 %count, 1
  br label %step
step:
  %count.1 = phi i64 [ %count.next, %add ], [ %count, %ok ]
  %next = add nuw nsw i64 %i, 1
  %again = icmp ult i64 %next, %bits
  br i1 %again, label %loop, label %done
bad1:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; i < n gives i >> 6 < (n + 63) >> 6, as 8 * (i >> 6) + 8 <= ((n + 63) >> 3 & 524280)
define void @words(i64 %n) {
entry:
  %small = icmp ult i64 %n, 1048577
  call void @llvm.assume(i1 %small)
  %none = icmp eq i64 %n, 0
  br i1 %none, label %done, label %start
start:
  %up = add nuw nsw i64 %n, 63
  %bytes = lshr i64 %up, 3
  %whole = and i64 %bytes, 524280
  br label %loop
loop:
  %i = phi i64 [ 0, %start ], [ %next, %ok ]
  %word = lshr i64 %i, 6
  %at = shl nuw nsw i64 %word, 3
  %in = icmp samesign ule i64 %at, %whole
  %left = sub nsw i64 %bytes, %at
  %room = icmp ugt i64 %left, 7
  %both = select i1 %in, i1 %room, i1 false
  br i1 %both, label %ok, label %bad1
ok:
  %next = add nuw nsw i64 %i, 1
  %more = icmp samesign ult i64 %next, %n
  br i1 %more, label %loop, label %done
bad1:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; the same counting down, which needs the bits of n + 63 above the mask to be 0 before rows are paired
define void @down(i64 %n, i64 %floor) {
entry:
  %small = icmp ult i64 %n, 1048577
  call void @llvm.assume(i1 %small)
  %some = icmp ugt i64 %n, %floor
  br i1 %some, label %start, label %done
start:
  %up = add nuw nsw i64 %n, 63
  %bytes = lshr i64 %up, 3
  %whole = and i64 %bytes, 524280
  br label %loop
loop:
  %j = phi i64 [ %n, %start ], [ %i, %ok ]
  %i = add i64 %j, -1
  %word = lshr i64 %i, 6
  %at = shl nuw nsw i64 %word, 3
  %in = icmp samesign ule i64 %at, %whole
  %left = sub nsw i64 %bytes, %at
  %room = icmp ugt i64 %left, 7
  %both = select i1 %in, i1 %room, i1 false
  br i1 %both, label %ok, label %bad1
ok:
  %more = icmp ugt i64 %i, %floor
  br i1 %more, label %loop, label %done
bad1:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; with no limit on n, the mask drops bits
define void @unlimited(i64 %n, i64 %floor) {
entry:
  %some = icmp ugt i64 %n, %floor
  br i1 %some, label %start, label %done
start:
  %up = add nuw nsw i64 %n, 63
  %bytes = lshr i64 %up, 3
  %whole = and i64 %bytes, 524280
  br label %loop
loop:
  %j = phi i64 [ %n, %start ], [ %i, %ok ]
  %i = add i64 %j, -1
  %word = lshr i64 %i, 6
  %at = shl nuw nsw i64 %word, 3
  %in = icmp samesign ule i64 %at, %whole
  %left = sub nsw i64 %bytes, %at
  %room = icmp ugt i64 %left, 7
  %both = select i1 %in, i1 %room, i1 false
  br i1 %both, label %ok, label %bad1
ok:
  %more = icmp ugt i64 %i, %floor
  br i1 %more, label %loop, label %done
bad1:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
