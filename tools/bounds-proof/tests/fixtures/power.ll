define void @power(i64 %x) {
entry:
  %x2 = mul nuw i64 %x, %x
  %x4 = mul nuw i64 %x2, %x2
  %x8 = mul nuw i64 %x4, %x4
  %x16 = mul nuw i64 %x8, %x8
  %x32 = mul nuw i64 %x16, %x16
  %x64 = mul nuw i64 %x32, %x32
  %x128 = mul nuw i64 %x64, %x64
  %zero = icmp eq i64 %x128, 0
  br i1 %zero, label %zero_path, label %nonzero_path
zero_path:
  call void @rws.unproved.1()
  unreachable
nonzero_path:
  call void @rws.unproved.2()
  unreachable
}
