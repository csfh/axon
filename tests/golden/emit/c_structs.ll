; ModuleID = 'tests/golden/emit/c_structs.xo'
source_filename = "tests/golden/emit/c_structs.xo"

%xo.shape.1 = type { [8 x i64] }
%xo.shape.0 = type { float, float }
%xo.shape.2 = type { i32, i16, i1 }

@c.type = private unnamed_addr constant [17 x i8] c"things_picture *\00"
@c.type.1 = private unnamed_addr constant [7 x i8] c"bool *\00"
@.str.0 = private unnamed_addr constant [1 x i8] c" "

; Function Attrs: nounwind
define void @xo.0() #0 {
entry:
  %uunwrap33 = alloca { i8, [1 x i64] }, align 8
  %uwrap24 = alloca { i8, [1 x i64] }, align 8
  %uwrap20 = alloca { i8, [1 x i64] }, align 8
  %uunwrap = alloca { i8, [1 x i64] }, align 8
  %uwrap10 = alloca { i8, [1 x i64] }, align 8
  %uwrap = alloca { i8, [1 x i64] }, align 8
  %c.union = alloca %xo.shape.1, align 8
  %c.home = alloca %xo.shape.1, align 8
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
  %slot.10 = alloca %xo.shape.0, align 8
  %slot.11 = alloca %xo.shape.1, align 8
  %slot.12 = alloca ptr, align 8
  %slot.13 = alloca ptr, align 8
  %slot.14 = alloca { i8, [1 x i64] }, align 8
  %slot.15 = alloca ptr, align 8
  %slot.16 = alloca { i8, [1 x i64] }, align 8
  %slot.17 = alloca { i8, [1 x i64] }, align 8
  %slot.18 = alloca ptr, align 8
  %slot.19 = alloca { i8, [1 x i64] }, align 8
  %region.13 = alloca [288 x i8], align 16
  %region.12 = alloca [288 x i8], align 16
  %strbuf = alloca { ptr, i64, i64 }, align 8
  %strlen = alloca i64, align 8
  store %xo.shape.0 { float 0.000000e+00, float 2.000000e+00 }, ptr %slot.10, align 4
  store %xo.shape.1 zeroinitializer, ptr %slot.11, align 4
  %load = load %xo.shape.1, ptr %slot.11, align 4
  store %xo.shape.1 %load, ptr %c.home, align 4
  %c = call i1 @things_next_event(ptr %c.home)
  %c.ret = insertvalue { i1, %xo.shape.1 } undef, i1 %c, 0
  %c.out = load %xo.shape.1, ptr %c.home, align 4
  %c.part = insertvalue { i1, %xo.shape.1 } %c.ret, %xo.shape.1 %c.out, 1
  %tfld = extractvalue { i1, %xo.shape.1 } %c.part, 0
  %tfld6 = extractvalue { i1, %xo.shape.1 } %c.part, 1
  store %xo.shape.1 %tfld6, ptr %slot.11, align 4
  br i1 %tfld, label %if.then, label %if.next

if.end:                                           ; preds = %if.next, %if.then
  call void @xo_region_init(ptr %region.13)
  %c7 = call ptr @things_picture_of(i32 1)
  %eq = icmp eq ptr %c7, null
  store ptr %c7, ptr %slot.15, align 8
  br i1 %eq, label %c.null, label %c.some

if.then:                                          ; preds = %entry
  call void @xo_region_init(ptr %region.12)
  %load8 = load %xo.shape.1, ptr %slot.11, align 4
  store %xo.shape.1 %load8, ptr %c.union, align 4
  %c.member = load %xo.shape.2, ptr %c.union, align 4
  %fld = extractvalue %xo.shape.2 %c.member, 1
  call void @xo_strbuf_init(ptr %strbuf)
  %zext = zext i16 %fld to i64
  call void @xo_strbuf_ui64(ptr %strbuf, i64 %zext)
  %sbuf = call ptr @xo_strbuf_finish_region(ptr %strbuf, ptr %region.12, ptr %strlen)
  %slen = load i64, ptr %strlen, align 4
  %s0 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf, 0
  %s1 = insertvalue { ptr, i64, ptr } %s0, i64 %slen, 1
  %s2 = insertvalue { ptr, i64, ptr } %s1, ptr null, 2
  call void @xo.1({ ptr, i64, ptr } %s2)
  call void @xo_region_destroy(ptr %region.12)
  br label %if.end

if.next:                                          ; preds = %entry
  br label %if.end

effect.end:                                       ; preds = %eff.none5, %c.there43, %eff.none
  ret void

c.null:                                           ; preds = %if.end
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap, align 4
  %utagp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap, i32 0, i32 0
  store i8 1, ptr %utagp, align 1
  %uval = load { i8, [1 x i64] }, ptr %uwrap, align 4
  store { i8, [1 x i64] } %uval, ptr %slot.14, align 4
  br label %c.found

c.some:                                           ; preds = %if.end
  %load9 = load ptr, ptr %slot.15, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap10, align 4
  %utagp11 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap10, i32 0, i32 0
  store i8 0, ptr %utagp11, align 1
  %upayp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap10, i32 0, i32 1
  store ptr %load9, ptr %upayp, align 8
  %uval12 = load { i8, [1 x i64] }, ptr %uwrap10, align 4
  store { i8, [1 x i64] } %uval12, ptr %slot.14, align 4
  br label %c.found

c.found:                                          ; preds = %c.some, %c.null
  %load13 = load { i8, [1 x i64] }, ptr %slot.14, align 4
  store { i8, [1 x i64] } %load13, ptr %slot.16, align 4
  %load14 = load { i8, [1 x i64] }, ptr %slot.16, align 4
  %utag = extractvalue { i8, [1 x i64] } %load14, 0
  %eq15 = icmp eq i8 %utag, 0
  br i1 %eq15, label %eff.some, label %eff.none

eff.some:                                         ; preds = %c.found
  %load16 = load { i8, [1 x i64] }, ptr %slot.16, align 4
  store { i8, [1 x i64] } %load16, ptr %uunwrap, align 4
  %upayp17 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap, i32 0, i32 1
  %upay = load ptr, ptr %upayp17, align 8
  store ptr %upay, ptr %slot.12, align 8
  %c18 = call ptr @things_keys(ptr null)
  %eq19 = icmp eq ptr %c18, null
  store ptr %c18, ptr %slot.18, align 8
  br i1 %eq19, label %c.null1, label %c.some2

eff.none:                                         ; preds = %c.found
  call void @xo_region_destroy(ptr %region.13)
  br label %effect.end

c.null1:                                          ; preds = %eff.some
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap20, align 4
  %utagp21 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap20, i32 0, i32 0
  store i8 1, ptr %utagp21, align 1
  %uval22 = load { i8, [1 x i64] }, ptr %uwrap20, align 4
  store { i8, [1 x i64] } %uval22, ptr %slot.17, align 4
  br label %c.found3

c.some2:                                          ; preds = %eff.some
  %load23 = load ptr, ptr %slot.18, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap24, align 4
  %utagp25 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap24, i32 0, i32 0
  store i8 0, ptr %utagp25, align 1
  %upayp26 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap24, i32 0, i32 1
  store ptr %load23, ptr %upayp26, align 8
  %uval27 = load { i8, [1 x i64] }, ptr %uwrap24, align 4
  store { i8, [1 x i64] } %uval27, ptr %slot.17, align 4
  br label %c.found3

c.found3:                                         ; preds = %c.some2, %c.null1
  %load28 = load { i8, [1 x i64] }, ptr %slot.17, align 4
  store { i8, [1 x i64] } %load28, ptr %slot.19, align 4
  %load29 = load { i8, [1 x i64] }, ptr %slot.19, align 4
  %utag30 = extractvalue { i8, [1 x i64] } %load29, 0
  %eq31 = icmp eq i8 %utag30, 0
  br i1 %eq31, label %eff.some4, label %eff.none5

eff.some4:                                        ; preds = %c.found3
  %load32 = load { i8, [1 x i64] }, ptr %slot.19, align 4
  store { i8, [1 x i64] } %load32, ptr %uunwrap33, align 4
  %upayp34 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap33, i32 0, i32 1
  %upay35 = load ptr, ptr %upayp34, align 8
  store ptr %upay35, ptr %slot.13, align 8
  %load36 = load %xo.shape.0, ptr %slot.10, align 4
  %fld37 = extractvalue %xo.shape.0 %load36, 1
  %load38 = load ptr, ptr %slot.12, align 8
  %c.isnull = icmp eq ptr %load38, null
  br i1 %c.isnull, label %c.null39, label %c.there

eff.none5:                                        ; preds = %c.found3
  call void @xo_region_destroy(ptr %region.13)
  br label %effect.end

c.null39:                                         ; preds = %eff.some4
  call void @xo_c_null(ptr @c.type)
  unreachable

c.there:                                          ; preds = %eff.some4
  %c.field = getelementptr i8, ptr %load38, i64 44
  %c.value = load %xo.shape.0, ptr %c.field, align 4
  %fld40 = extractvalue %xo.shape.0 %c.value, 1
  %load41 = load ptr, ptr %slot.13, align 8
  %c.isnull44 = icmp eq ptr %load41, null
  br i1 %c.isnull44, label %c.null42, label %c.there43

c.null42:                                         ; preds = %c.there
  call void @xo_c_null(ptr @c.type.1)
  unreachable

c.there43:                                        ; preds = %c.there
  %c.elem = getelementptr i8, ptr %load41, i64 3
  %c.value45 = load i1, ptr %c.elem, align 1
  call void @xo_strbuf_init(ptr %strbuf)
  call void @xo_strbuf_f32(ptr %strbuf, float %fld37)
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  call void @xo_strbuf_f32(ptr %strbuf, float %fld40)
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  %zext46 = zext i1 %c.value45 to i8
  call void @xo_strbuf_bool(ptr %strbuf, i8 %zext46)
  %sbuf47 = call ptr @xo_strbuf_finish_region(ptr %strbuf, ptr %region.13, ptr %strlen)
  %slen48 = load i64, ptr %strlen, align 4
  %s049 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf47, 0
  %s150 = insertvalue { ptr, i64, ptr } %s049, i64 %slen48, 1
  %s251 = insertvalue { ptr, i64, ptr } %s150, ptr null, 2
  call void @xo.1({ ptr, i64, ptr } %s251)
  call void @xo_region_destroy(ptr %region.13)
  br label %effect.end
}

; Function Attrs: nounwind
define void @xo.1({ ptr, i64, ptr } %0) #0 {
entry:
  %slot.0 = alloca { ptr, i64, ptr }, align 8
  store { ptr, i64, ptr } %0, ptr %slot.0, align 8
  %load = load { ptr, i64, ptr }, ptr %slot.0, align 8
  %sptr = extractvalue { ptr, i64, ptr } %load, 0
  %slen = extractvalue { ptr, i64, ptr } %load, 1
  call void @xo_print_bytes(ptr %sptr, i64 %slen)
  ret void
}

; Function Attrs: nounwind
declare i1 @things_next_event(ptr) #0

; Function Attrs: nounwind
declare void @xo_region_init(ptr) #0

; Function Attrs: nounwind
declare ptr @things_picture_of(i32) #0

; Function Attrs: nounwind
declare void @xo_strbuf_init(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_ui64(ptr, i64) #0

; Function Attrs: nounwind
declare ptr @xo_strbuf_finish_region(ptr, ptr, ptr) #0

; Function Attrs: nounwind
declare void @xo_region_destroy(ptr) #0

; Function Attrs: nounwind
declare ptr @things_keys(ptr) #0

; Function Attrs: nounwind
declare void @xo_c_null(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_f32(ptr, float) #0

; Function Attrs: nounwind
declare void @xo_strbuf_bytes(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @xo_strbuf_bool(ptr, i8) #0

; Function Attrs: nounwind
declare void @xo_print_bytes(ptr, i64) #0

attributes #0 = { nounwind }
