; A choice of a constant or a value, compared with a constant.

; a pointer that is null where a flag is set, and is not null
define void @through(ptr noundef %p, i1 noundef %c, i64 noundef %n) {
entry:
  %q = select i1 %c, ptr null, ptr %p
  %size = select i1 %c, i64 0, i64 %n
  %some = icmp ne ptr %q, null
  br i1 %some, label %use, label %done
use:
  %in = icmp eq i64 %size, %n
  br i1 %in, label %done, label %bad1
bad1:
  call void @rws.unproved.1()
  unreachable
done:
  ret void
}

; it is null where the flag is not set, too, if the other pointer is
define void @either(ptr noundef %p, i1 noundef %c, i64 noundef %n) {
entry:
  %q = select i1 %c, ptr null, ptr %p
  %size = select i1 %c, i64 0, i64 %n
  %none = icmp eq ptr %q, null
  br i1 %none, label %use, label %done
use:
  %in = icmp eq i64 %size, 0
  br i1 %in, label %done, label %bad2
bad2:
  call void @rws.unproved.2()
  unreachable
done:
  ret void
}

; a count that is 0 where the flag is set, or was 0
define void @counted(i32 noundef %count, i1 noundef %c, i64 noundef %n) {
entry:
  %kept = select i1 %c, i32 0, i32 %count
  %size = select i1 %c, i64 0, i64 %n
  %none = icmp eq i32 %kept, 0
  br i1 %none, label %done, label %use
use:
  %in = icmp eq i64 %size, %n
  %some = icmp ne i32 %count, 0
  %both = and i1 %in, %some
  br i1 %both, label %done, label %bad3
bad3:
  call void @rws.unproved.3()
  unreachable
done:
  ret void
}

; 7 where the flag is set says nothing of a test for 0
define void @seven(i32 noundef %count, i1 noundef %c, i64 noundef %n) {
entry:
  %kept = select i1 %c, i32 7, i32 %count
  %size = select i1 %c, i64 0, i64 %n
  %none = icmp eq i32 %kept, 0
  br i1 %none, label %done, label %use
use:
  %in = icmp eq i64 %size, %n
  br i1 %in, label %done, label %bad4
bad4:
  call void @rws.unproved.4()
  unreachable
done:
  ret void
}
