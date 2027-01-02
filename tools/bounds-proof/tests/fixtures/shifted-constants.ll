; A constant shifted by a register, and a count of leading zeros.

; the mask of a table for up to 2048 entries: 2 << bits_for(limit - 1)
define void @mask(i32 noundef %limit) {
entry:
  %few = icmp ult i32 %limit, 2049
  %some = icmp ugt i32 %limit, 1
  %both = and i1 %few, %some
  br i1 %both, label %at, label %done
at:
  %less = add nsw i32 %limit, -1
  %zeros = tail call range(i32 0, 33) i32 @llvm.ctlz.i32(i32 %less, i1 true)
  %bits = sub nuw nsw i32 32, %zeros
  %two = shl i32 2, %bits
  %mask = add i32 %two, -1
  %in = icmp ult i32 %mask, 4096
  br i1 %in, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; 2049 entries take one more bit
define void @more(i32 noundef %limit) {
entry:
  %few = icmp ult i32 %limit, 2050
  %some = icmp ugt i32 %limit, 1
  %both = and i1 %few, %some
  br i1 %both, label %at, label %done
at:
  %less = add nsw i32 %limit, -1
  %zeros = tail call range(i32 0, 33) i32 @llvm.ctlz.i32(i32 %less, i1 true)
  %bits = sub nuw nsw i32 32, %zeros
  %two = shl i32 2, %bits
  %mask = add i32 %two, -1
  %in = icmp ult i32 %mask, 4096
  br i1 %in, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

define void @one(i32 noundef %b) {
entry:
  %few = icmp ult i32 %b, 12
  br i1 %few, label %at, label %done
at:
  %size = shl i32 1, %b
  %least = icmp ugt i32 %size, 0
  %most = icmp ult i32 %size, 2049
  %in = and i1 %least, %most
  br i1 %in, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; 4 shifted by 30 places is nothing in 32 bits
define void @lost(i32 noundef %b) {
entry:
  %few = icmp ult i32 %b, 32
  br i1 %few, label %at, label %done
at:
  %size = shl i32 4, %b
  %least = icmp ugt i32 %size, 3
  br i1 %least, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}

; nothing bounds the shift
define void @any(i32 noundef %b) {
entry:
  %size = shl i32 1, %b
  %most = icmp ult i32 %size, 2049
  br i1 %most, label %done, label %bad5
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}

; a number below 2^20 has 44 leading zeros of 64 at least, and may have 45
define void @zeros(i64 noundef %x) {
entry:
  %small = icmp ult i64 %x, 1048576
  br i1 %small, label %at, label %done
at:
  %zeros = tail call range(i64 0, 65) i64 @llvm.ctlz.i64(i64 %x, i1 false)
  %least = icmp ugt i64 %zeros, 43
  br i1 %least, label %next, label %bad6
bad6:
  call void @rws.unproved.6()
  unreachable
next:
  %exact = icmp ult i64 %zeros, 45
  br i1 %exact, label %done, label %bad7
bad7:
  call void @rws.unproved.7()
  unreachable
done:
  ret void
}
