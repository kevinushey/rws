define void @scaled(i8 %row, i8 %column, i8 %stride) {
entry:
  %r = zext i8 %row to i64
  %c = zext i8 %column to i64
  %s = zext i8 %stride to i64
  %block = mul i8 %column, %stride
  %offset = add i8 %block, %row
  %actual = zext i8 %offset to i64
  %wide = mul nuw i64 %c, %s
  %full = add nuw i64 %wide, %r
  %above = icmp ugt i64 %actual, %full
  br i1 %above, label %bad1, label %sum
sum:
  %plus = add i8 %row, %stride
  %expanded = zext i8 %plus to i64
  %limit = add nuw i64 %expanded, 256
  %total = add nuw i64 %r, %s
  %lost = icmp ugt i64 %total, %limit
  br i1 %lost, label %bad2, label %diff
diff:
  %less = sub i8 %row, %stride
  %distance = zext i8 %less to i64
  %back = add nuw i64 %distance, %s
  %short = icmp ult i64 %back, %r
  br i1 %short, label %bad3, label %edge
edge:
  %wrap = icmp ult i64 %actual, %full
  br i1 %wrap, label %bad4, label %underflow
underflow:
  %long = icmp ugt i64 %back, %r
  br i1 %long, label %bad5, label %done
bad1:
  call void @rws.unproved.1()
  unreachable
bad2:
  call void @rws.unproved.2()
  unreachable
bad3:
  call void @rws.unproved.3()
  unreachable
bad4:
  call void @rws.unproved.4()
  unreachable
bad5:
  call void @rws.unproved.5()
  unreachable
done:
  ret void
}
