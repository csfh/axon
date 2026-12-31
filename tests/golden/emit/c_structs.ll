; ModuleID = 'tests/golden/emit/c_structs.xo'
source_filename = "tests/golden/emit/c_structs.xo"

%axon.shape.2 = type { [8 x i64] }
%axon.shape.0 = type { float, float }
%axon.shape.4 = type { i32, i16, i1 }

@c.type = private unnamed_addr constant [23 x i8] c"const things_picture *\00"
@c.type.1 = private unnamed_addr constant [13 x i8] c"const bool *\00"
@.str.0 = private unnamed_addr constant [1 x i8] c" "
@c.type.2 = private unnamed_addr constant [16 x i8] c"things_canvas *\00"
@c.type.3 = private unnamed_addr constant [16 x i8] c"things_canvas *\00"
@c.type.4 = private unnamed_addr constant [16 x i8] c"things_canvas *\00"
@c.type.5 = private unnamed_addr constant [7 x i8] c"ui16 *\00"

; Function Attrs: nounwind
define void @axon.0() #0 {
entry:
  %uunwrap73 = alloca { i8, [1 x i64] }, align 8
  %uwrap64 = alloca { i8, [1 x i64] }, align 8
  %uwrap60 = alloca { i8, [1 x i64] }, align 8
  %uunwrap41 = alloca { i8, [1 x i64] }, align 8
  %uwrap32 = alloca { i8, [1 x i64] }, align 8
  %uwrap28 = alloca { i8, [1 x i64] }, align 8
  %uunwrap = alloca { i8, [1 x i64] }, align 8
  %uwrap18 = alloca { i8, [1 x i64] }, align 8
  %uwrap = alloca { i8, [1 x i64] }, align 8
  %c.union = alloca %axon.shape.2, align 8
  %c.home = alloca %axon.shape.2, align 8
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
  %slot.10 = alloca %axon.shape.0, align 8
  %slot.11 = alloca %axon.shape.2, align 8
  %slot.12 = alloca ptr, align 8
  %slot.13 = alloca ptr, align 8
  %slot.14 = alloca ptr, align 8
  %slot.15 = alloca { i8, [1 x i64] }, align 8
  %slot.16 = alloca ptr, align 8
  %slot.17 = alloca { i8, [1 x i64] }, align 8
  %slot.18 = alloca { i8, [1 x i64] }, align 8
  %slot.19 = alloca ptr, align 8
  %slot.20 = alloca { i8, [1 x i64] }, align 8
  %slot.21 = alloca { i8, [1 x i64] }, align 8
  %slot.22 = alloca ptr, align 8
  %slot.23 = alloca { i8, [1 x i64] }, align 8
  %region.13 = alloca [288 x i8], align 16
  %region.12 = alloca [288 x i8], align 16
  %strbuf = alloca { ptr, i64, i64, [103 x i8] }, align 8
  %strlen = alloca i64, align 8
  store %axon.shape.0 { float 0.000000e+00, float 2.000000e+00 }, ptr %slot.10, align 4
  store %axon.shape.2 zeroinitializer, ptr %slot.11, align 4
  %load = load %axon.shape.2, ptr %slot.11, align 4
  store %axon.shape.2 %load, ptr %c.home, align 4
  %c = call i1 @things_next_event(ptr %c.home)
  %c.ret = insertvalue { i1, %axon.shape.2 } undef, i1 %c, 0
  %c.out = load %axon.shape.2, ptr %c.home, align 4
  %c.part = insertvalue { i1, %axon.shape.2 } %c.ret, %axon.shape.2 %c.out, 1
  %tfld = extractvalue { i1, %axon.shape.2 } %c.part, 0
  %tfld12 = extractvalue { i1, %axon.shape.2 } %c.part, 1
  store %axon.shape.2 %tfld12, ptr %slot.11, align 4
  br i1 %tfld, label %if.then, label %if.next

if.end:                                           ; preds = %if.next, %if.then
  call void @axon_region_init(ptr %region.13)
  %c13 = call ptr @things_picture_of(i32 1)
  %eq = icmp eq ptr %c13, null
  store ptr %c13, ptr %slot.16, align 8
  br i1 %eq, label %c.null, label %c.some

if.then:                                          ; preds = %entry
  call void @axon_region_init(ptr %region.12)
  %load14 = load %axon.shape.2, ptr %slot.11, align 4
  store %axon.shape.2 %load14, ptr %c.union, align 4
  %c.member = load %axon.shape.4, ptr %c.union, align 4
  %fld = extractvalue %axon.shape.4 %c.member, 1
  call void @axon_strbuf_open_region(ptr %strbuf, ptr %region.12)
  %zext = zext i16 %fld to i64
  call void @axon_strbuf_ui64(ptr %strbuf, i64 %zext)
  %sbuf = call ptr @axon_strbuf_finish_region(ptr %strbuf, ptr %region.12, ptr %strlen)
  %slen = load i64, ptr %strlen, align 4
  %s0 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf, 0
  %s1 = insertvalue { ptr, i64, ptr } %s0, i64 %slen, 1
  %s2 = insertvalue { ptr, i64, ptr } %s1, ptr null, 2
  call void @axon.1({ ptr, i64, ptr } %s2)
  call void @axon_region_destroy(ptr %region.12)
  br label %if.end

if.next:                                          ; preds = %entry
  br label %if.end

effect.end:                                       ; preds = %eff.none5, %c.there51, %eff.none
  %c15 = call ptr @things_new_canvas(i32 2)
  %eq16 = icmp eq ptr %c15, null
  store ptr %c15, ptr %slot.22, align 8
  br i1 %eq16, label %c.null7, label %c.some8

c.null:                                           ; preds = %if.end
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap, align 4
  %utagp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap, i32 0, i32 0
  store i8 1, ptr %utagp, align 1
  %uval = load { i8, [1 x i64] }, ptr %uwrap, align 4
  store { i8, [1 x i64] } %uval, ptr %slot.15, align 4
  br label %c.found

c.some:                                           ; preds = %if.end
  %load17 = load ptr, ptr %slot.16, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap18, align 4
  %utagp19 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap18, i32 0, i32 0
  store i8 0, ptr %utagp19, align 1
  %upayp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap18, i32 0, i32 1
  store ptr %load17, ptr %upayp, align 8
  %uval20 = load { i8, [1 x i64] }, ptr %uwrap18, align 4
  store { i8, [1 x i64] } %uval20, ptr %slot.15, align 4
  br label %c.found

c.found:                                          ; preds = %c.some, %c.null
  %load21 = load { i8, [1 x i64] }, ptr %slot.15, align 4
  store { i8, [1 x i64] } %load21, ptr %slot.17, align 4
  %load22 = load { i8, [1 x i64] }, ptr %slot.17, align 4
  %utag = extractvalue { i8, [1 x i64] } %load22, 0
  %eq23 = icmp eq i8 %utag, 0
  br i1 %eq23, label %eff.some, label %eff.none

eff.some:                                         ; preds = %c.found
  %load24 = load { i8, [1 x i64] }, ptr %slot.17, align 4
  store { i8, [1 x i64] } %load24, ptr %uunwrap, align 4
  %upayp25 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap, i32 0, i32 1
  %upay = load ptr, ptr %upayp25, align 8
  store ptr %upay, ptr %slot.12, align 8
  %c26 = call ptr @things_keys(ptr null)
  %eq27 = icmp eq ptr %c26, null
  store ptr %c26, ptr %slot.19, align 8
  br i1 %eq27, label %c.null1, label %c.some2

eff.none:                                         ; preds = %c.found
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

c.null1:                                          ; preds = %eff.some
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap28, align 4
  %utagp29 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap28, i32 0, i32 0
  store i8 1, ptr %utagp29, align 1
  %uval30 = load { i8, [1 x i64] }, ptr %uwrap28, align 4
  store { i8, [1 x i64] } %uval30, ptr %slot.18, align 4
  br label %c.found3

c.some2:                                          ; preds = %eff.some
  %load31 = load ptr, ptr %slot.19, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap32, align 4
  %utagp33 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap32, i32 0, i32 0
  store i8 0, ptr %utagp33, align 1
  %upayp34 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap32, i32 0, i32 1
  store ptr %load31, ptr %upayp34, align 8
  %uval35 = load { i8, [1 x i64] }, ptr %uwrap32, align 4
  store { i8, [1 x i64] } %uval35, ptr %slot.18, align 4
  br label %c.found3

c.found3:                                         ; preds = %c.some2, %c.null1
  %load36 = load { i8, [1 x i64] }, ptr %slot.18, align 4
  store { i8, [1 x i64] } %load36, ptr %slot.20, align 4
  %load37 = load { i8, [1 x i64] }, ptr %slot.20, align 4
  %utag38 = extractvalue { i8, [1 x i64] } %load37, 0
  %eq39 = icmp eq i8 %utag38, 0
  br i1 %eq39, label %eff.some4, label %eff.none5

eff.some4:                                        ; preds = %c.found3
  %load40 = load { i8, [1 x i64] }, ptr %slot.20, align 4
  store { i8, [1 x i64] } %load40, ptr %uunwrap41, align 4
  %upayp42 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap41, i32 0, i32 1
  %upay43 = load ptr, ptr %upayp42, align 8
  store ptr %upay43, ptr %slot.13, align 8
  %load44 = load %axon.shape.0, ptr %slot.10, align 4
  %fld45 = extractvalue %axon.shape.0 %load44, 1
  %load46 = load ptr, ptr %slot.12, align 8
  %c.isnull = icmp eq ptr %load46, null
  br i1 %c.isnull, label %c.null47, label %c.there

eff.none5:                                        ; preds = %c.found3
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

effect.end6:                                      ; preds = %eff.none11, %c.there93
  ret void

c.null7:                                          ; preds = %effect.end
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap60, align 4
  %utagp61 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap60, i32 0, i32 0
  store i8 1, ptr %utagp61, align 1
  %uval62 = load { i8, [1 x i64] }, ptr %uwrap60, align 4
  store { i8, [1 x i64] } %uval62, ptr %slot.21, align 4
  br label %c.found9

c.some8:                                          ; preds = %effect.end
  %load63 = load ptr, ptr %slot.22, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap64, align 4
  %utagp65 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap64, i32 0, i32 0
  store i8 0, ptr %utagp65, align 1
  %upayp66 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap64, i32 0, i32 1
  store ptr %load63, ptr %upayp66, align 8
  %uval67 = load { i8, [1 x i64] }, ptr %uwrap64, align 4
  store { i8, [1 x i64] } %uval67, ptr %slot.21, align 4
  br label %c.found9

c.found9:                                         ; preds = %c.some8, %c.null7
  %load68 = load { i8, [1 x i64] }, ptr %slot.21, align 4
  store { i8, [1 x i64] } %load68, ptr %slot.23, align 4
  %load69 = load { i8, [1 x i64] }, ptr %slot.23, align 4
  %utag70 = extractvalue { i8, [1 x i64] } %load69, 0
  %eq71 = icmp eq i8 %utag70, 0
  br i1 %eq71, label %eff.some10, label %eff.none11

eff.some10:                                       ; preds = %c.found9
  %load72 = load { i8, [1 x i64] }, ptr %slot.23, align 4
  store { i8, [1 x i64] } %load72, ptr %uunwrap73, align 4
  %upayp74 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap73, i32 0, i32 1
  %upay75 = load ptr, ptr %upayp74, align 8
  store ptr %upay75, ptr %slot.14, align 8
  %load76 = load ptr, ptr %slot.14, align 8
  %c.isnull79 = icmp eq ptr %load76, null
  br i1 %c.isnull79, label %c.null77, label %c.there78

eff.none11:                                       ; preds = %c.found9
  br label %effect.end6

c.null47:                                         ; preds = %eff.some4
  call void @axon_c_null(ptr @c.type)
  unreachable

c.there:                                          ; preds = %eff.some4
  %c.field = getelementptr i8, ptr %load46, i64 44
  %c.value = load %axon.shape.0, ptr %c.field, align 4
  %fld48 = extractvalue %axon.shape.0 %c.value, 1
  %load49 = load ptr, ptr %slot.13, align 8
  %c.isnull52 = icmp eq ptr %load49, null
  br i1 %c.isnull52, label %c.null50, label %c.there51

c.null50:                                         ; preds = %c.there
  call void @axon_c_null(ptr @c.type.1)
  unreachable

c.there51:                                        ; preds = %c.there
  %c.elem = getelementptr i8, ptr %load49, i64 3
  %c.value53 = load i1, ptr %c.elem, align 1
  call void @axon_strbuf_open_region(ptr %strbuf, ptr %region.13)
  call void @axon_strbuf_f32(ptr %strbuf, float %fld45)
  call void @axon_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  call void @axon_strbuf_f32(ptr %strbuf, float %fld48)
  call void @axon_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  %zext54 = zext i1 %c.value53 to i8
  call void @axon_strbuf_bool(ptr %strbuf, i8 %zext54)
  %sbuf55 = call ptr @axon_strbuf_finish_region(ptr %strbuf, ptr %region.13, ptr %strlen)
  %slen56 = load i64, ptr %strlen, align 4
  %s057 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf55, 0
  %s158 = insertvalue { ptr, i64, ptr } %s057, i64 %slen56, 1
  %s259 = insertvalue { ptr, i64, ptr } %s158, ptr null, 2
  call void @axon.1({ ptr, i64, ptr } %s259)
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

c.null77:                                         ; preds = %eff.some10
  call void @axon_c_null(ptr @c.type.2)
  unreachable

c.there78:                                        ; preds = %eff.some10
  %c.field80 = getelementptr i8, ptr %load76, i64 32
  %c.value81 = load ptr, ptr %c.field80, align 8
  %c.isnull84 = icmp eq ptr %c.value81, null
  br i1 %c.isnull84, label %c.null82, label %c.there83

c.null82:                                         ; preds = %c.there78
  call void @axon_c_null(ptr @c.type.3)
  unreachable

c.there83:                                        ; preds = %c.there78
  %c.field85 = getelementptr i8, ptr %c.value81, i64 60
  store float 1.000000e+00, ptr %c.field85, align 4
  %load86 = load ptr, ptr %slot.14, align 8
  %c.isnull89 = icmp eq ptr %load86, null
  br i1 %c.isnull89, label %c.null87, label %c.there88

c.null87:                                         ; preds = %c.there83
  call void @axon_c_null(ptr @c.type.4)
  unreachable

c.there88:                                        ; preds = %c.there83
  %c.field90 = getelementptr i8, ptr %load86, i64 16
  %c.value91 = load ptr, ptr %c.field90, align 8
  %c.isnull94 = icmp eq ptr %c.value91, null
  br i1 %c.isnull94, label %c.null92, label %c.there93

c.null92:                                         ; preds = %c.there88
  call void @axon_c_null(ptr @c.type.5)
  unreachable

c.there93:                                        ; preds = %c.there88
  %c.elem95 = getelementptr i8, ptr %c.value91, i64 2
  store i16 7, ptr %c.elem95, align 2
  br label %effect.end6
}

; Function Attrs: nounwind
define void @axon.1({ ptr, i64, ptr } %0) #0 {
entry:
  %slot.0 = alloca { ptr, i64, ptr }, align 8
  store { ptr, i64, ptr } %0, ptr %slot.0, align 8
  %load = load { ptr, i64, ptr }, ptr %slot.0, align 8
  %sptr = extractvalue { ptr, i64, ptr } %load, 0
  %slen = extractvalue { ptr, i64, ptr } %load, 1
  call void @axon_print_bytes(ptr %sptr, i64 %slen)
  ret void
}

; Function Attrs: nounwind
declare i1 @things_next_event(ptr) #0

; Function Attrs: nounwind
declare void @axon_region_init(ptr) #0

; Function Attrs: nounwind
declare ptr @things_picture_of(i32) #0

; Function Attrs: nounwind
declare void @axon_strbuf_open_region(ptr, ptr) #0

; Function Attrs: nounwind
declare void @axon_strbuf_ui64(ptr, i64) #0

; Function Attrs: nounwind
declare ptr @axon_strbuf_finish_region(ptr, ptr, ptr) #0

; Function Attrs: nounwind
declare void @axon_region_destroy(ptr) #0

; Function Attrs: nounwind
declare ptr @things_new_canvas(i32) #0

; Function Attrs: nounwind
declare ptr @things_keys(ptr) #0

; Function Attrs: nounwind
declare void @axon_c_null(ptr) #0

; Function Attrs: nounwind
declare void @axon_strbuf_f32(ptr, float) #0

; Function Attrs: nounwind
declare void @axon_strbuf_bytes(ptr, ptr, i64) #0

; Function Attrs: nounwind
declare void @axon_strbuf_bool(ptr, i8) #0

; Function Attrs: nounwind
declare void @axon_print_bytes(ptr, i64) #0

attributes #0 = { nounwind }
