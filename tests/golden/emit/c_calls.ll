; ModuleID = 'tests/golden/emit/c_calls.xo'
source_filename = "tests/golden/emit/c_calls.xo"

@.str.0 = private unnamed_addr constant [4 x i8] c"blue"
@c.str = private unnamed_addr constant [5 x i8] c"blue\00"
@xo_rt_rc_mode = external global i8
@.str.1 = private unnamed_addr constant [46 x i8] c"the text for things.open has a zero byte in it"
@.str.2 = private unnamed_addr constant [4 x i8] c"box "

; Function Attrs: nounwind
define void @xo.0() #0 {
entry:
  %uunwrap = alloca { i8, [3 x i64] }, align 8
  %uwrap27 = alloca { i8, [3 x i64] }, align 8
  %c.room = alloca [256 x i8], align 1
  %uwrap = alloca { i8, [3 x i64] }, align 8
  %c.home4 = alloca i32, align 4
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
  %slot.13 = alloca { i8, [3 x i64] }, align 8
  %slot.14 = alloca { ptr, i64, ptr }, align 8
  %slot.15 = alloca i32, align 4
  %slot.16 = alloca ptr, align 8
  %slot.17 = alloca { i8, [3 x i64] }, align 8
  store { ptr, i64, ptr } zeroinitializer, ptr %slot.14, align 8
  %strbuf = alloca { ptr, i64, i64 }, align 8
  %strlen = alloca i64, align 8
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
  %rtp = extractvalue { ptr, i64, ptr } %call, 0
  %rtl = extractvalue { ptr, i64, ptr } %call, 1
  %rt = call i64 @xo_str_find_byte(ptr %rtp, i64 %rtl, i64 0, i64 0)
  %ge = icmp sge i64 %rt, 0
  %old = load { ptr, i64, ptr }, ptr %slot.14, align 8
  %owner = extractvalue { ptr, i64, ptr } %old, 2
  %rcnull = icmp eq ptr %owner, null
  br i1 %rcnull, label %rc.done, label %rc.mode

effect.end:                                       ; preds = %rc.done39
  store i32 0, ptr %slot.12, align 4
  %load3 = load i32, ptr %slot.12, align 4
  store i32 %load3, ptr %c.home4, align 4
  %c5 = call i1 @things_size(ptr %c.home4, ptr null)
  %c.ret6 = insertvalue { i1, i32 } undef, i1 %c5, 0
  %c.out7 = load i32, ptr %c.home4, align 4
  %c.part8 = insertvalue { i1, i32 } %c.ret6, i32 %c.out7, 1
  %tfld9 = extractvalue { i1, i32 } %c.part8, 0
  %tfld10 = extractvalue { i1, i32 } %c.part8, 1
  store i32 %tfld10, ptr %slot.12, align 4
  %load11 = load i32, ptr %slot.12, align 4
  call void @xo.2(i32 %load11)
  %c12 = call i8 @things_i8(i8 signext -3)
  call void @xo.3(i8 %c12)
  %c13 = call i16 @things_ui16(i16 zeroext 9)
  call void @xo.4(i16 %c13)
  %c14 = call i1 @things_not(i1 zeroext true)
  call void @xo.5(i1 %c14)
  call void @things_nothing()
  ret void

c.nul:                                            ; preds = %rc.done
  store { i8, [3 x i64] } zeroinitializer, ptr %uwrap, align 4
  %utagp = getelementptr inbounds nuw { i8, [3 x i64] }, ptr %uwrap, i32 0, i32 0
  store i8 1, ptr %utagp, align 1
  %upayp = getelementptr inbounds nuw { i8, [3 x i64] }, ptr %uwrap, i32 0, i32 1
  store { ptr, i64, ptr } { ptr @.str.1, i64 46, ptr null }, ptr %upayp, align 8
  %uval = load { i8, [3 x i64] }, ptr %uwrap, align 4
  store { i8, [3 x i64] } %uval, ptr %slot.13, align 4
  br label %c.done

c.done:                                           ; preds = %c.freed, %c.nul
  %load15 = load { i8, [3 x i64] }, ptr %slot.13, align 4
  store { i8, [3 x i64] } %load15, ptr %slot.17, align 4
  %load16 = load { i8, [3 x i64] }, ptr %slot.17, align 4
  %utag = extractvalue { i8, [3 x i64] } %load16, 0
  %eq = icmp eq i8 %utag, 0
  br i1 %eq, label %eff.ok, label %eff.err

c.text:                                           ; preds = %rc.done
  %load17 = load { ptr, i64, ptr }, ptr %slot.14, align 8
  %load18 = load i32, ptr %slot.15, align 4
  %load19 = load ptr, ptr %slot.16, align 8
  %ctp = extractvalue { ptr, i64, ptr } %load17, 0
  %ctl = extractvalue { ptr, i64, ptr } %load17, 1
  %c.text20 = call ptr @xo_c_give(ptr %ctp, i64 %ctl, ptr %c.room)
  store ptr %load19, ptr %c.home, align 8
  %c21 = call i32 @things_open(ptr %c.text20, i32 %load18, ptr %c.home)
  %c.fits = icmp eq ptr %c.text20, %c.room
  br i1 %c.fits, label %c.freed, label %c.free

eff.ok:                                           ; preds = %c.done
  %old31 = load { ptr, i64, ptr }, ptr %slot.14, align 8
  %owner32 = extractvalue { ptr, i64, ptr } %old31, 2
  %rcnull40 = icmp eq ptr %owner32, null
  br i1 %rcnull40, label %rc.done39, label %rc.mode33

eff.err:                                          ; preds = %c.done
  %load47 = load { i8, [3 x i64] }, ptr %slot.17, align 4
  store { i8, [3 x i64] } %load47, ptr %uunwrap, align 4
  %upayp48 = getelementptr inbounds nuw { i8, [3 x i64] }, ptr %uunwrap, i32 0, i32 1
  %upay = load { ptr, i64, ptr }, ptr %upayp48, align 8
  call void @xo_strbuf_init(ptr %strbuf)
  %sptr = extractvalue { ptr, i64, ptr } %upay, 0
  %slen = extractvalue { ptr, i64, ptr } %upay, 1
  call void @xo_strbuf_bytes(ptr %strbuf, ptr %sptr, i64 %slen)
  call void @xo_strbuf_eprint_destroy(ptr %strbuf)
  %old49 = load { ptr, i64, ptr }, ptr %slot.14, align 8
  %owner50 = extractvalue { ptr, i64, ptr } %old49, 2
  %rcnull58 = icmp eq ptr %owner50, null
  br i1 %rcnull58, label %rc.done57, label %rc.mode51

rc.mode:                                          ; preds = %entry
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

rc.done:                                          ; preds = %rc.slow, %rc.edge, %rc.check, %entry
  store { ptr, i64, ptr } zeroinitializer, ptr %slot.14, align 8
  store { ptr, i64, ptr } %call, ptr %slot.14, align 8
  store i32 100, ptr %slot.15, align 4
  store ptr %load2, ptr %slot.16, align 8
  br i1 %ge, label %c.nul, label %c.text

c.free:                                           ; preds = %c.text
  call void @xo_c_take(ptr %c.text20)
  br label %c.freed

c.freed:                                          ; preds = %c.free, %c.text
  %c.ret22 = insertvalue { i32, ptr } undef, i32 %c21, 0
  %c.out23 = load ptr, ptr %c.home, align 8
  %c.part24 = insertvalue { i32, ptr } %c.ret22, ptr %c.out23, 1
  %tfld25 = extractvalue { i32, ptr } %c.part24, 0
  %tfld26 = extractvalue { i32, ptr } %c.part24, 1
  store ptr %tfld26, ptr %slot.11, align 8
  store { i8, [3 x i64] } zeroinitializer, ptr %uwrap27, align 4
  %utagp28 = getelementptr inbounds nuw { i8, [3 x i64] }, ptr %uwrap27, i32 0, i32 0
  store i8 0, ptr %utagp28, align 1
  %upayp29 = getelementptr inbounds nuw { i8, [3 x i64] }, ptr %uwrap27, i32 0, i32 1
  store i32 %tfld25, ptr %upayp29, align 4
  %uval30 = load { i8, [3 x i64] }, ptr %uwrap27, align 4
  store { i8, [3 x i64] } %uval30, ptr %slot.13, align 4
  br label %c.done

rc.mode33:                                        ; preds = %eff.ok
  %rchdr41 = getelementptr i8, ptr %owner32, i64 -32
  %rcmode42 = load i8, ptr @xo_rt_rc_mode, align 1
  switch i8 %rcmode42, label %rc.slow38 [
    i8 0, label %rc.plain34
    i8 1, label %rc.atomic35
  ]

rc.plain34:                                       ; preds = %rc.mode33
  %rcplain43 = load i64, ptr %rchdr41, align 4
  %rcnext44 = add i64 %rcplain43, -1
  store i64 %rcnext44, ptr %rchdr41, align 4
  br label %rc.check36

rc.atomic35:                                      ; preds = %rc.mode33
  %1 = atomicrmw add ptr %rchdr41, i64 -1 acq_rel, align 8
  br label %rc.check36

rc.check36:                                       ; preds = %rc.atomic35, %rc.plain34
  %rcprev45 = phi i64 [ %rcplain43, %rc.plain34 ], [ %1, %rc.atomic35 ]
  %rcedge46 = icmp ule i64 %rcprev45, 1
  br i1 %rcedge46, label %rc.edge37, label %rc.done39

rc.edge37:                                        ; preds = %rc.check36
  call void @xo_rc_release_last(ptr %owner32, i64 %rcprev45)
  br label %rc.done39

rc.slow38:                                        ; preds = %rc.mode33
  call void @xo_rc_release(ptr %owner32)
  br label %rc.done39

rc.done39:                                        ; preds = %rc.slow38, %rc.edge37, %rc.check36, %eff.ok
  store { ptr, i64, ptr } zeroinitializer, ptr %slot.14, align 8
  br label %effect.end

rc.mode51:                                        ; preds = %eff.err
  %rchdr59 = getelementptr i8, ptr %owner50, i64 -32
  %rcmode60 = load i8, ptr @xo_rt_rc_mode, align 1
  switch i8 %rcmode60, label %rc.slow56 [
    i8 0, label %rc.plain52
    i8 1, label %rc.atomic53
  ]

rc.plain52:                                       ; preds = %rc.mode51
  %rcplain61 = load i64, ptr %rchdr59, align 4
  %rcnext62 = add i64 %rcplain61, -1
  store i64 %rcnext62, ptr %rchdr59, align 4
  br label %rc.check54

rc.atomic53:                                      ; preds = %rc.mode51
  %2 = atomicrmw add ptr %rchdr59, i64 -1 acq_rel, align 8
  br label %rc.check54

rc.check54:                                       ; preds = %rc.atomic53, %rc.plain52
  %rcprev63 = phi i64 [ %rcplain61, %rc.plain52 ], [ %2, %rc.atomic53 ]
  %rcedge64 = icmp ule i64 %rcprev63, 1
  br i1 %rcedge64, label %rc.edge55, label %rc.done57

rc.edge55:                                        ; preds = %rc.check54
  call void @xo_rc_release_last(ptr %owner50, i64 %rcprev63)
  br label %rc.done57

rc.slow56:                                        ; preds = %rc.mode51
  call void @xo_rc_release(ptr %owner50)
  br label %rc.done57

rc.done57:                                        ; preds = %rc.slow56, %rc.edge55, %rc.check54, %eff.err
  store { ptr, i64, ptr } zeroinitializer, ptr %slot.14, align 8
  call void @xo_set_err_exit()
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
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.2, i64 4)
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
declare i64 @xo_str_find_byte(ptr, i64, i64, i64) #0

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
declare ptr @xo_c_give(ptr, i64, ptr) #0

; Function Attrs: nounwind
declare void @xo_c_take(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_init(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_bytes(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @xo_strbuf_eprint_destroy(ptr) #0

; Function Attrs: nounwind
declare void @xo_set_err_exit() #0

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
