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
  %region.11 = alloca [288 x i8], align 16
  %region.12 = alloca [288 x i8], align 16
  %strbuf = alloca { ptr, i64, i64, [104 x i8] }, align 8
  %strlen = alloca i64, align 8
  call void @xo_region_init(ptr %region.11)
  store %xo.shape.0 { float 0.000000e+00, float 2.000000e+00 }, ptr %slot.10, align 4
  store %xo.shape.1 zeroinitializer, ptr %slot.11, align 4
  %load = load %xo.shape.1, ptr %slot.11, align 4
  store %xo.shape.1 %load, ptr %c.home, align 4
  %c = call i1 @things_next_event(ptr %c.home)
  %c.ret = insertvalue { i1, %xo.shape.1 } undef, i1 %c, 0
  %c.out = load %xo.shape.1, ptr %c.home, align 4
  %c.part = insertvalue { i1, %xo.shape.1 } %c.ret, %xo.shape.1 %c.out, 1
  %tfld = extractvalue { i1, %xo.shape.1 } %c.part, 0
  %tfld1 = extractvalue { i1, %xo.shape.1 } %c.part, 1
  store %xo.shape.1 %tfld1, ptr %slot.11, align 4
  br i1 %tfld, label %if.then, label %if.next

if.end:                                           ; preds = %if.next, %if.then
  %c2 = call ptr @things_picture_of(i32 1)
  store ptr %c2, ptr %slot.12, align 8
  %c3 = call ptr @things_keys(ptr null)
  store ptr %c3, ptr %slot.13, align 8
  %load4 = load %xo.shape.0, ptr %slot.10, align 4
  %fld = extractvalue %xo.shape.0 %load4, 1
  %load5 = load ptr, ptr %slot.12, align 8
  %c.isnull = icmp eq ptr %load5, null
  br i1 %c.isnull, label %c.null, label %c.there

if.then:                                          ; preds = %entry
  call void @xo_region_init(ptr %region.12)
  %load14 = load %xo.shape.1, ptr %slot.11, align 4
  store %xo.shape.1 %load14, ptr %c.union, align 4
  %c.member = load %xo.shape.2, ptr %c.union, align 4
  %fld15 = extractvalue %xo.shape.2 %c.member, 1
  %sbroom16 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 3
  %sbf17 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 0
  store ptr %sbroom16, ptr %sbf17, align 8
  %sbf18 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 1
  store i64 0, ptr %sbf18, align 4
  %sbf19 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 2
  store i64 104, ptr %sbf19, align 4
  %zext20 = zext i16 %fld15 to i64
  call void @xo_strbuf_ui64(ptr %strbuf, i64 %zext20)
  %sbuf21 = call ptr @xo_strbuf_finish_region(ptr %strbuf, ptr %region.12, ptr %strlen)
  %slen22 = load i64, ptr %strlen, align 4
  %s023 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf21, 0
  %s124 = insertvalue { ptr, i64, ptr } %s023, i64 %slen22, 1
  %s225 = insertvalue { ptr, i64, ptr } %s124, ptr null, 2
  call void @xo.1({ ptr, i64, ptr } %s225)
  call void @xo_region_destroy(ptr %region.12)
  br label %if.end

if.next:                                          ; preds = %entry
  br label %if.end

c.null:                                           ; preds = %if.end
  call void @xo_c_null(ptr @c.type)
  unreachable

c.there:                                          ; preds = %if.end
  %c.field = getelementptr i8, ptr %load5, i64 44
  %c.value = load %xo.shape.0, ptr %c.field, align 4
  %fld6 = extractvalue %xo.shape.0 %c.value, 1
  %load7 = load ptr, ptr %slot.13, align 8
  %c.isnull10 = icmp eq ptr %load7, null
  br i1 %c.isnull10, label %c.null8, label %c.there9

c.null8:                                          ; preds = %c.there
  call void @xo_c_null(ptr @c.type.1)
  unreachable

c.there9:                                         ; preds = %c.there
  %c.elem = getelementptr i8, ptr %load7, i64 3
  %c.value11 = load i1, ptr %c.elem, align 1
  %sbroom = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 3
  %sbf = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 0
  store ptr %sbroom, ptr %sbf, align 8
  %sbf12 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 1
  store i64 0, ptr %sbf12, align 4
  %sbf13 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 2
  store i64 104, ptr %sbf13, align 4
  call void @xo_strbuf_f32(ptr %strbuf, float %fld)
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  call void @xo_strbuf_f32(ptr %strbuf, float %fld6)
  call void @xo_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  %zext = zext i1 %c.value11 to i8
  call void @xo_strbuf_bool(ptr %strbuf, i8 %zext)
  %sbuf = call ptr @xo_strbuf_finish_region(ptr %strbuf, ptr %region.11, ptr %strlen)
  %slen = load i64, ptr %strlen, align 4
  %s0 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf, 0
  %s1 = insertvalue { ptr, i64, ptr } %s0, i64 %slen, 1
  %s2 = insertvalue { ptr, i64, ptr } %s1, ptr null, 2
  call void @xo.1({ ptr, i64, ptr } %s2)
  call void @xo_region_destroy(ptr %region.11)
  ret void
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
declare void @xo_region_init(ptr) #0

; Function Attrs: nounwind
declare i1 @things_next_event(ptr) #0

; Function Attrs: nounwind
declare ptr @things_picture_of(i32) #0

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
declare ptr @xo_strbuf_finish_region(ptr, ptr, ptr) #0

; Function Attrs: nounwind
declare void @xo_region_destroy(ptr) #0

; Function Attrs: nounwind
declare void @xo_strbuf_ui64(ptr, i64) #0

; Function Attrs: nounwind
declare void @xo_print_bytes(ptr, i64) #0

attributes #0 = { nounwind }
