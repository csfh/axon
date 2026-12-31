; ModuleID = 'tests/golden/emit/strings.axon'
source_filename = "tests/golden/emit/strings.axon"

@.str.0 = private unnamed_addr constant [2 x i8] c"hi"

; Function Attrs: nounwind
define i1 @axon.0() #0 {
entry:
  %slot.0 = alloca { ptr, i64, ptr }, align 8
  %slot.1 = alloca { ptr, i64, ptr }, align 8
  %main.result = alloca i1, align 1
  store { ptr, i64, ptr } { ptr @.str.0, i64 2, ptr null }, ptr %slot.0, align 8
  store { ptr, i64, ptr } { ptr @.str.0, i64 2, ptr null }, ptr %slot.1, align 8
  %load = load { ptr, i64, ptr }, ptr %slot.0, align 8
  %load1 = load { ptr, i64, ptr }, ptr %slot.1, align 8
  %aptr = extractvalue { ptr, i64, ptr } %load, 0
  %alen = extractvalue { ptr, i64, ptr } %load, 1
  %bptr = extractvalue { ptr, i64, ptr } %load1, 0
  %blen = extractvalue { ptr, i64, ptr } %load1, 1
  %streq = call i1 @axon.text_eq(ptr %aptr, i64 %alen, ptr %bptr, i64 %blen)
  store i1 %streq, ptr %main.result, align 1
  br label %main.exit

main.exit:                                        ; preds = %entry
  %result = load i1, ptr %main.result, align 1
  ret i1 %result
}

; Function Attrs: alwaysinline
define internal i1 @axon.text_eq(ptr %0, i64 %1, ptr %2, i64 %3) #1 {
len:
  %leneq = icmp eq i64 %1, %3
  br i1 %leneq, label %some, label %no

some:                                             ; preds = %len
  %empty = icmp eq i64 %1, 0
  br i1 %empty, label %yes, label %first

first:                                            ; preds = %some
  %x = load i8, ptr %0, align 1
  %y = load i8, ptr %2, align 1
  %firsteq = icmp eq i8 %x, %y
  br i1 %firsteq, label %rest, label %no

rest:                                             ; preds = %first
  %order = call i32 @memcmp(ptr %0, ptr %2, i64 %1)
  %same = icmp eq i32 %order, 0
  ret i1 %same

yes:                                              ; preds = %some
  ret i1 true

no:                                               ; preds = %first, %len
  ret i1 false
}

declare i32 @memcmp(ptr, ptr, i64)

attributes #0 = { nounwind }
attributes #1 = { alwaysinline }
