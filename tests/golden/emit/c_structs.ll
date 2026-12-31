; ModuleID = 'tests/golden/emit/c_structs.axon'
source_filename = "tests/golden/emit/c_structs.axon"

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
  %uunwrap79 = alloca { i8, [1 x i64] }, align 8
  %uwrap70 = alloca { i8, [1 x i64] }, align 8
  %uwrap66 = alloca { i8, [1 x i64] }, align 8
  %uunwrap43 = alloca { i8, [1 x i64] }, align 8
  %uwrap34 = alloca { i8, [1 x i64] }, align 8
  %uwrap30 = alloca { i8, [1 x i64] }, align 8
  %uunwrap = alloca { i8, [1 x i64] }, align 8
  %uwrap20 = alloca { i8, [1 x i64] }, align 8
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
  %strbuf = alloca { ptr, i64, i64, [104 x i8] }, align 8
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
  %sbroom = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 3
  %sbf = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 0
  store ptr %sbroom, ptr %sbf, align 8
  %sbf15 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 1
  store i64 0, ptr %sbf15, align 4
  %sbf16 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 2
  store i64 104, ptr %sbf16, align 4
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

effect.end:                                       ; preds = %eff.none5, %c.there53, %eff.none
  %c17 = call ptr @things_new_canvas(i32 2)
  %eq18 = icmp eq ptr %c17, null
  store ptr %c17, ptr %slot.22, align 8
  br i1 %eq18, label %c.null7, label %c.some8

c.null:                                           ; preds = %if.end
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap, align 4
  %utagp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap, i32 0, i32 0
  store i8 1, ptr %utagp, align 1
  %uval = load { i8, [1 x i64] }, ptr %uwrap, align 4
  store { i8, [1 x i64] } %uval, ptr %slot.15, align 4
  br label %c.found

c.some:                                           ; preds = %if.end
  %load19 = load ptr, ptr %slot.16, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap20, align 4
  %utagp21 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap20, i32 0, i32 0
  store i8 0, ptr %utagp21, align 1
  %upayp = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap20, i32 0, i32 1
  store ptr %load19, ptr %upayp, align 8
  %uval22 = load { i8, [1 x i64] }, ptr %uwrap20, align 4
  store { i8, [1 x i64] } %uval22, ptr %slot.15, align 4
  br label %c.found

c.found:                                          ; preds = %c.some, %c.null
  %load23 = load { i8, [1 x i64] }, ptr %slot.15, align 4
  store { i8, [1 x i64] } %load23, ptr %slot.17, align 4
  %load24 = load { i8, [1 x i64] }, ptr %slot.17, align 4
  %utag = extractvalue { i8, [1 x i64] } %load24, 0
  %eq25 = icmp eq i8 %utag, 0
  br i1 %eq25, label %eff.some, label %eff.none

eff.some:                                         ; preds = %c.found
  %load26 = load { i8, [1 x i64] }, ptr %slot.17, align 4
  store { i8, [1 x i64] } %load26, ptr %uunwrap, align 4
  %upayp27 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap, i32 0, i32 1
  %upay = load ptr, ptr %upayp27, align 8
  store ptr %upay, ptr %slot.12, align 8
  %c28 = call ptr @things_keys(ptr null)
  %eq29 = icmp eq ptr %c28, null
  store ptr %c28, ptr %slot.19, align 8
  br i1 %eq29, label %c.null1, label %c.some2

eff.none:                                         ; preds = %c.found
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

c.null1:                                          ; preds = %eff.some
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap30, align 4
  %utagp31 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap30, i32 0, i32 0
  store i8 1, ptr %utagp31, align 1
  %uval32 = load { i8, [1 x i64] }, ptr %uwrap30, align 4
  store { i8, [1 x i64] } %uval32, ptr %slot.18, align 4
  br label %c.found3

c.some2:                                          ; preds = %eff.some
  %load33 = load ptr, ptr %slot.19, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap34, align 4
  %utagp35 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap34, i32 0, i32 0
  store i8 0, ptr %utagp35, align 1
  %upayp36 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap34, i32 0, i32 1
  store ptr %load33, ptr %upayp36, align 8
  %uval37 = load { i8, [1 x i64] }, ptr %uwrap34, align 4
  store { i8, [1 x i64] } %uval37, ptr %slot.18, align 4
  br label %c.found3

c.found3:                                         ; preds = %c.some2, %c.null1
  %load38 = load { i8, [1 x i64] }, ptr %slot.18, align 4
  store { i8, [1 x i64] } %load38, ptr %slot.20, align 4
  %load39 = load { i8, [1 x i64] }, ptr %slot.20, align 4
  %utag40 = extractvalue { i8, [1 x i64] } %load39, 0
  %eq41 = icmp eq i8 %utag40, 0
  br i1 %eq41, label %eff.some4, label %eff.none5

eff.some4:                                        ; preds = %c.found3
  %load42 = load { i8, [1 x i64] }, ptr %slot.20, align 4
  store { i8, [1 x i64] } %load42, ptr %uunwrap43, align 4
  %upayp44 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap43, i32 0, i32 1
  %upay45 = load ptr, ptr %upayp44, align 8
  store ptr %upay45, ptr %slot.13, align 8
  %load46 = load %axon.shape.0, ptr %slot.10, align 4
  %fld47 = extractvalue %axon.shape.0 %load46, 1
  %load48 = load ptr, ptr %slot.12, align 8
  %c.isnull = icmp eq ptr %load48, null
  br i1 %c.isnull, label %c.null49, label %c.there

eff.none5:                                        ; preds = %c.found3
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

effect.end6:                                      ; preds = %eff.none11, %c.there99
  ret void

c.null7:                                          ; preds = %effect.end
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap66, align 4
  %utagp67 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap66, i32 0, i32 0
  store i8 1, ptr %utagp67, align 1
  %uval68 = load { i8, [1 x i64] }, ptr %uwrap66, align 4
  store { i8, [1 x i64] } %uval68, ptr %slot.21, align 4
  br label %c.found9

c.some8:                                          ; preds = %effect.end
  %load69 = load ptr, ptr %slot.22, align 8
  store { i8, [1 x i64] } zeroinitializer, ptr %uwrap70, align 4
  %utagp71 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap70, i32 0, i32 0
  store i8 0, ptr %utagp71, align 1
  %upayp72 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uwrap70, i32 0, i32 1
  store ptr %load69, ptr %upayp72, align 8
  %uval73 = load { i8, [1 x i64] }, ptr %uwrap70, align 4
  store { i8, [1 x i64] } %uval73, ptr %slot.21, align 4
  br label %c.found9

c.found9:                                         ; preds = %c.some8, %c.null7
  %load74 = load { i8, [1 x i64] }, ptr %slot.21, align 4
  store { i8, [1 x i64] } %load74, ptr %slot.23, align 4
  %load75 = load { i8, [1 x i64] }, ptr %slot.23, align 4
  %utag76 = extractvalue { i8, [1 x i64] } %load75, 0
  %eq77 = icmp eq i8 %utag76, 0
  br i1 %eq77, label %eff.some10, label %eff.none11

eff.some10:                                       ; preds = %c.found9
  %load78 = load { i8, [1 x i64] }, ptr %slot.23, align 4
  store { i8, [1 x i64] } %load78, ptr %uunwrap79, align 4
  %upayp80 = getelementptr inbounds nuw { i8, [1 x i64] }, ptr %uunwrap79, i32 0, i32 1
  %upay81 = load ptr, ptr %upayp80, align 8
  store ptr %upay81, ptr %slot.14, align 8
  %load82 = load ptr, ptr %slot.14, align 8
  %c.isnull85 = icmp eq ptr %load82, null
  br i1 %c.isnull85, label %c.null83, label %c.there84

eff.none11:                                       ; preds = %c.found9
  br label %effect.end6

c.null49:                                         ; preds = %eff.some4
  call void @axon_c_null(ptr @c.type)
  unreachable

c.there:                                          ; preds = %eff.some4
  %c.field = getelementptr i8, ptr %load48, i64 44
  %c.value = load %axon.shape.0, ptr %c.field, align 4
  %fld50 = extractvalue %axon.shape.0 %c.value, 1
  %load51 = load ptr, ptr %slot.13, align 8
  %c.isnull54 = icmp eq ptr %load51, null
  br i1 %c.isnull54, label %c.null52, label %c.there53

c.null52:                                         ; preds = %c.there
  call void @axon_c_null(ptr @c.type.1)
  unreachable

c.there53:                                        ; preds = %c.there
  %c.elem = getelementptr i8, ptr %load51, i64 3
  %c.value55 = load i1, ptr %c.elem, align 1
  %sbroom56 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 3
  %sbf57 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 0
  store ptr %sbroom56, ptr %sbf57, align 8
  %sbf58 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 1
  store i64 0, ptr %sbf58, align 4
  %sbf59 = getelementptr inbounds nuw { ptr, i64, i64, [104 x i8] }, ptr %strbuf, i32 0, i32 2
  store i64 104, ptr %sbf59, align 4
  call void @axon_strbuf_f32(ptr %strbuf, float %fld47)
  call void @axon_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  call void @axon_strbuf_f32(ptr %strbuf, float %fld50)
  call void @axon_strbuf_bytes(ptr %strbuf, ptr @.str.0, i64 1)
  %zext60 = zext i1 %c.value55 to i8
  call void @axon_strbuf_bool(ptr %strbuf, i8 %zext60)
  %sbuf61 = call ptr @axon_strbuf_finish_region(ptr %strbuf, ptr %region.13, ptr %strlen)
  %slen62 = load i64, ptr %strlen, align 4
  %s063 = insertvalue { ptr, i64, ptr } undef, ptr %sbuf61, 0
  %s164 = insertvalue { ptr, i64, ptr } %s063, i64 %slen62, 1
  %s265 = insertvalue { ptr, i64, ptr } %s164, ptr null, 2
  call void @axon.1({ ptr, i64, ptr } %s265)
  call void @axon_region_destroy(ptr %region.13)
  br label %effect.end

c.null83:                                         ; preds = %eff.some10
  call void @axon_c_null(ptr @c.type.2)
  unreachable

c.there84:                                        ; preds = %eff.some10
  %c.field86 = getelementptr i8, ptr %load82, i64 32
  %c.value87 = load ptr, ptr %c.field86, align 8
  %c.isnull90 = icmp eq ptr %c.value87, null
  br i1 %c.isnull90, label %c.null88, label %c.there89

c.null88:                                         ; preds = %c.there84
  call void @axon_c_null(ptr @c.type.3)
  unreachable

c.there89:                                        ; preds = %c.there84
  %c.field91 = getelementptr i8, ptr %c.value87, i64 60
  store float 1.000000e+00, ptr %c.field91, align 4
  %load92 = load ptr, ptr %slot.14, align 8
  %c.isnull95 = icmp eq ptr %load92, null
  br i1 %c.isnull95, label %c.null93, label %c.there94

c.null93:                                         ; preds = %c.there89
  call void @axon_c_null(ptr @c.type.4)
  unreachable

c.there94:                                        ; preds = %c.there89
  %c.field96 = getelementptr i8, ptr %load92, i64 16
  %c.value97 = load ptr, ptr %c.field96, align 8
  %c.isnull100 = icmp eq ptr %c.value97, null
  br i1 %c.isnull100, label %c.null98, label %c.there99

c.null98:                                         ; preds = %c.there94
  call void @axon_c_null(ptr @c.type.5)
  unreachable

c.there99:                                        ; preds = %c.there94
  %c.elem101 = getelementptr i8, ptr %c.value97, i64 2
  store i16 7, ptr %c.elem101, align 2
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
