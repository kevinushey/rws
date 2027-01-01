; Proofs by each way into a block that no register tells apart.

; 4 * count + 8 * exceptions <= n: a width of 4 has no exceptions, a width of 8 has count / 8 of them at most
define void @width(i64 %n, i32 %w, i32 %e) {
entry:
  %small = icmp ult i64 %n, 262145
  call void @llvm.assume(i1 %small)
  %four = icmp eq i32 %w, 4
  %eight = icmp eq i32 %w, 8
  %either = or i1 %four, %eight
  call void @llvm.assume(i1 %either)
  %t = trunc nuw nsw i64 %n to i32
  %c32 = udiv i32 %t, %w
  %c = zext nneg i32 %c32 to i64
  %ez = zext i32 %e to i64
  %c8 = lshr i64 %c, 3
  %many = icmp samesign ult i64 %c8, %ez
  br i1 %many, label %fail, label %next
next:
  br i1 %four, label %narrow, label %join
narrow:
  %none = icmp eq i32 %e, 0
  br i1 %none, label %join, label %fail
join:
  %a = shl nuw nsw i64 %c, 2
  %b32 = shl i32 %e, 3
  %b = zext i32 %b32 to i64
  %len = add nuw nsw i64 %a, %b
  %ok = icmp samesign ult i64 %len, 262145
  br i1 %ok, label %done, label %bad1
fail:
  ret void
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; the same with no test of the exceptions where the width is 4
define void @unguarded(i64 %n, i32 %w, i32 %e) {
entry:
  %small = icmp ult i64 %n, 262145
  call void @llvm.assume(i1 %small)
  %four = icmp eq i32 %w, 4
  %eight = icmp eq i32 %w, 8
  %either = or i1 %four, %eight
  call void @llvm.assume(i1 %either)
  %t = trunc nuw nsw i64 %n to i32
  %c32 = udiv i32 %t, %w
  %c = zext nneg i32 %c32 to i64
  %ez = zext i32 %e to i64
  %c8 = lshr i64 %c, 3
  %many = icmp samesign ult i64 %c8, %ez
  br i1 %many, label %fail, label %next
next:
  br label %join
narrow:
  %none = icmp eq i32 %e, 0
  br i1 %none, label %join, label %fail
join:
  %a = shl nuw nsw i64 %c, 2
  %b32 = shl i32 %e, 3
  %b = zext i32 %b32 to i64
  %len = add nuw nsw i64 %a, %b
  %ok = icmp samesign ult i64 %len, 262145
  br i1 %ok, label %done, label %bad1
fail:
  ret void
bad1:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; two joins, one after the other: what is known of %e depends on the way into the first, of %f on the way into the second
define void @nested(i64 %n, i64 %e, i64 %f, i1 %a, i1 %b) {
entry:
  %small = icmp ult i64 %n, 1001
  call void @llvm.assume(i1 %small)
  br i1 %a, label %left, label %right
left:
  %none = icmp eq i64 %e, 0
  br i1 %none, label %join, label %fail
right:
  %few = icmp ule i64 %e, %n
  br i1 %few, label %join, label %fail
join:
  br i1 %b, label %left2, label %right2
left2:
  %none2 = icmp eq i64 %f, 0
  br i1 %none2, label %join2, label %fail
right2:
  %few2 = icmp ule i64 %f, %n
  br i1 %few2, label %join2, label %fail
join2:
  %sum = add i64 %e, %f
  %ok = icmp ult i64 %sum, 2001
  br i1 %ok, label %next, label %bad1
next:
  %ok2 = icmp ult i64 %sum, 2000
  br i1 %ok2, label %done, label %bad2
fail:
  ret void
bad1:
  call void @rws.unproved.3()
  unreachable
bad2:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; a loop head is not split: what holds on the way in does not hold on the way around
define void @loophead(i64 %n, ptr %p) {
entry:
  %some = icmp ugt i64 %n, 0
  br i1 %some, label %loop, label %done
loop:
  %i = phi i64 [ 0, %entry ], [ %next, %ok ]
  %first = icmp ult i64 %i, 1
  br i1 %first, label %ok, label %bad1
ok:
  %next = add nuw nsw i64 %i, 1
  %again = icmp ult i64 %next, %n
  br i1 %again, label %loop, label %done
bad1:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
