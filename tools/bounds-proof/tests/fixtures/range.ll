define void @range(i64 %x) {
entry:
  %y = call i64 @llvm.umin.i64(i64 range(i64 1024, 4503599627370497) %x, i64 65536)
  %ok = icmp ugt i64 %y, 1024
  br i1 %ok, label %fail, label %done
fail:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}
