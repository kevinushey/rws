define void @recognizer(i32 %n, i32 %tag) {
entry:
  %shift = add i32 %n, -1024
  %fits = icmp ult i32 %shift, 261121
  br i1 %fits, label %bounded, label %outside
bounded:
  %low = icmp ult i32 %n, 1024
  %high = icmp ugt i32 %n, 262144
  %bad = or i1 %low, %high
  br i1 %bad, label %bad2, label %lookup
outside:
  %below = icmp ult i32 %n, 1024
  br i1 %below, label %bad1, label %done
lookup:
  switch i32 %tag, label %zero [
    i32 1, label %one
    i32 2, label %two
    i32 3, label %three
    i32 4, label %four
    i32 5, label %five
    i32 6, label %six
  ]
zero:
  br label %join
one:
  br label %join
two:
  br label %join
three:
  br label %join
four:
  br label %join
five:
  br label %join
six:
  br label %join
join:
  %width = phi i32 [ 0, %zero ], [ 0, %one ], [ 0, %two ], [ 0, %three ], [ 0, %four ], [ 34, %five ], [ 38, %six ]
  %too_long = icmp ugt i32 %width, 38
  br i1 %too_long, label %bad4, label %edge
edge:
  %last = icmp eq i32 %n, 262144
  br i1 %last, label %bad3, label %done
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
done:
  ret void
}
