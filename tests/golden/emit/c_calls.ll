; ModuleID = 'tests/golden/emit/c_calls.xo'
source_filename = "tests/golden/emit/c_calls.xo"

@.str.0 = private unnamed_addr constant [4 x i8] c"blue"
@c.str = private unnamed_addr constant [5 x i8] c"blue\00"
@xo_rt_rc_mode = external global i8
@.str.1 = private unnamed_addr constant [4 x i8] c"box "

; Function Attrs: nounwind
define void @xo.0() #0 {
entry:
  %c.home10 = alloca i32, align 4
  %c.room = alloca [256 x i8], align 1
  %c.home = alloca ptr, align 8
  %slot.0 = alloca ptr, align 8
  %slot.1 = alloca ptr, align 8
  %slot.2 = alloca ptr, align 8
  %slot.3 = alloca ptr, align 8
  %slot.4 = alloca ptr, align 8
  %slot.5 = alloca ptr, align 8
  %slot.6 = alloca ptr, align 8
  %slot.7 = alloca ptr, align 8
  %slot.8 = alloca ptr, align 8
  %slot.9 = alloca ptr, align 8
  %slot.10 = alloca ptr, align 8
  %slot.11 = alloca ptr, align 8
  %slot.12 = alloca i32, align 4
  store ptr null, ptr %slot.11, align 8
  %load = load ptr, ptr %slot.11, align 8
  store ptr %load, ptr %c.home, align 8
  %c = call i32 @things_open(ptr @c.str, i32 5, ptr %c.home)
  %c.ret = insertvalue { i32, ptr } undef, i32 %c, 0
  %c.out = load ptr, ptr %c.home, align 8
  %c.part = insertvalue { i32, ptr } %c.ret, ptr %c.out, 1
  %tfld = extractvalue { i32, ptr } %c.part, 0
  %tfld1 = extractvalue { i32, ptr } %c.part, 1
  store ptr %tfld1, ptr %slot.11, align 8
  %call = call { ptr, i64, ptr } @xo.1(i64 1)
  %load2 = load ptr, ptr %slot.11, align 8
  %ctp = extractvalue { ptr, i64, ptr } %call, 0
  %ctl = extractvalue { ptr, i64, ptr } %call, 1
  %c.text = call ptr @xo_c_give(ptr %ctp, i64 %ctl, i8 1, ptr %c.room)
  store ptr %load2, ptr %c.home, align 8
  %c3 = call i32 @things_open(ptr %c.text, i32 100, ptr %c.home)
  %c.fits = icmp eq ptr %c.text, %c.room
  br i1 %c.fits, label %c.freed, label %c.free

c.free:                                           ; preds = %entry
  call void @xo_c_take(ptr %c.text)
  br label %c.freed

c.freed:                                          ; preds = %c.free, %entry
  %c.ret4 = insertvalue { i32, ptr } undef, i32 %c3, 0
  %c.out5 = load ptr, ptr %c.home, align 8
  %c.part6 = insertvalue { i32, ptr } %c.ret4, ptr %c.out5, 1
  %owner = extractvalue { ptr, i64, ptr } %call, 2
  %rcnull = icmp eq ptr %owner, null
  br i1 %rcnull, label %rc.done, label %rc.mode

rc.mode:                                          ; preds = %c.freed
  %rchdr = getelementptr i8, ptr %owner, i64 -32
  %rcmode = load i8, ptr @xo_rt_rc_mode, align 1
  switch i8 %rcmode, label %rc.slow [
    i8 0, label %rc.plain
    i8 1, label %rc.atomic
  ]

rc.plain:                                         ; preds = %rc.mode
  %rcplain = load i64, ptr %rchdr, align 4
  %rcnext = add i64 %rcplain, -1
  store i64 %rcnext, ptr %rchdr, align 4
  br label %rc.check

rc.atomic:                                        ; preds = %rc.mode
  %0 = atomicrmw add ptr %rchdr, i64 -1 acq_rel, align 8
  br label %rc.check

rc.check:                                         ; preds = %rc.atomic, %rc.plain
  %rcprev = phi i64 [ %rcplain, %rc.plain ], [ %0, %rc.atomic ]
  %rcedge = icmp ule i64 %rcprev, 1
  br i1 %rcedge, label %rc.edge, label %rc.done

rc.edge:                                          ; preds = %rc.check
  call void @xo_rc_release_last(ptr %owner, i64 %rcprev)
  br label %rc.done

rc.slow:                                          ; preds = %rc.mode
  call void @xo_rc_release(ptr %owner)
  br label %rc.done

rc.done:                                          ; preds = %rc.slow, %rc.edge, %rc.check, %c.freed
  %tfld7 = extractvalue { i32, ptr } %c.part6, 0
  %tfld8 = extractvalue { i32, ptr } %c.part6, 1
  store ptr %tfld8, ptr %slot.11, align 8
  store i32 0, ptr %slot.12, align 4
  %load9 = load i32, ptr %slot.12, align 4
  store i32 %load9, ptr %c.home10, align 4
  %c11 = call i1 @things_size(ptr %c.home10, ptr null)
  %c.ret12 = insertvalue { i1, i32 } undef, i1 %c11, 0
  %c.out13 = load i32, ptr %c.home10, align 4
  %c.part14 = insertvalue { i1, i32 } %c.ret12, i32 %c.out13, 1
  %tfld15 = extractvalue { i1, i32 } %c.part14, 0
  %tfld16 = extractvalue { i1, i32 } %c.part14, 1
  store i32 %tfld16, ptr %slot.12, align 4
  %load17 = load i32, ptr %slot.12, align 4
  call void @xo.2(i32 %load17)
  %c18 = call i8 @things_i8(i8 signext -3)
  call void @xo.3(i8 %c18)
  %c19 = call i16 @things_ui16(i16 zeroext 9)
  call void @xo.4(i16 %c19)
  %c20 = call i1 @things_not(i1 zeroext true)
  call void @xo.5(i1 %c20)
  call void @things_nothing()
  ret void
}

; Function Attrs: nounwind
define { ptr, i64, ptr } @xo.1(i64 %0) #0 {
entry:
  %slot.0 = alloca i64, align 8
  %strbuf = alloca { ptr, i64, i64 }, align 8
  %strlen = alloca i64, align 8
  store i64 %0, ptr %slot.0, align 4
  %load = load i64, ptr %slot.0, align 4
  call void @xo_strbuf_init(ptr %strbuf)
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.1, i64 4)
  call void @xo_strbuf_i64(ptr %strbuf, i64 %load)
  %sbuf = call ptr @xo_strbuf_finish_rc(ptr %strbuf, ptr %strlen)
  %slen = load i64, ptr %strlen, align 4
  %s0 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf, 0
  %s1 = insertvalue { ptr, i64, ptr } %s0, i64 %slen, 1
  %s2 = insertvalue { ptr, i64, ptr } %s1, ptr %sbuf, 2
  ret { ptr, i64, ptr } %s2
}

; Function Attrs: nounwind
define void @xo.2(i32 %0) #0 {
entry:
  %slot.0 = alloca i32, align 4
  store i32 %0, ptr %slot.0, align 4
  %load = load i32, ptr %slot.0, align 4
  %sext = sext i32 %load to i64
  call void @xo_print_i64(i64 %sext)
  ret void
}

; Function Attrs: nounwind
define void @xo.3(i8 %0) #0 {
entry:
  %slot.0 = alloca i8, align 1
  store i8 %0, ptr %slot.0, align 1
  %load = load i8, ptr %slot.0, align 1
  %sext = sext i8 %load to i64
  call void @xo_print_i64(i64 %sext)
  ret void
}

; Function Attrs: nounwind
define void @xo.4(i16 %0) #0 {
entry:
  %slot.0 = alloca i16, align 2
  store i16 %0, ptr %slot.0, align 2
  %load = load i16, ptr %slot.0, align 2
  %zext = zext i16 %load to i64
  call void @xo_print_ui64(i64 %zext)
  ret void
}

; Function Attrs: nounwind
define void @xo.5(i1 %0) #0 {
entry:
  %slot.0 = alloca i1, align 1
  store i1 %0, ptr %slot.0, align 1
  %load = load i1, ptr %slot.0, align 1
  %zext = zext i1 %load to i8
  call void @xo_print_bool(i8 %zext)
  ret void
}

; Function Attrs: nounwind
declare i32 @things_open(ptr, i32, ptr) #0

; Function Attrs: nounwind
declare ptr @xo_c_give(ptr, i64, i8, ptr) #0

; Function Attrs: nounwind
declare void @xo_c_take(ptr) #0

; Function Attrs: nounwind
declare void @xo_rc_release(ptr) #0

; Function Attrs: nounwind
declare void @xo_rc_release_last(ptr, i64) #0

; Function Attrs: nounwind
declare i1 @things_size(ptr, ptr) #0

; Function Attrs: nounwind
declare i8 @things_i8(i8) #0

; Function Attrs: nounwind
declare i16 @things_ui16(i16) #0

; Function Attrs: nounwind
declare i1 @things_not(i1) #0

; Function Attrs: nounwind
declare void @things_nothing() #0

; Function Attrs: nounwind
declare void @xo_strbuf_init(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_bytes(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @xo_strbuf_i64(ptr, i64) #0

; Function Attrs: nounwind
declare ptr @xo_strbuf_finish_rc(ptr, ptr) #0

; Function Attrs: nounwind
declare void @xo_print_i64(i64) #0

; Function Attrs: nounwind
declare void @xo_print_ui64(i64) #0

; Function Attrs: nounwind
declare void @xo_print_bool(i8) #0

attributes #0 = { nounwind }
