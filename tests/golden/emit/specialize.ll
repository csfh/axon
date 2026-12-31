; ModuleID = 'tests/golden/emit/specialize.axon'
source_filename = "tests/golden/emit/specialize.axon"

; Function Attrs: nounwind
define i64 @axon.0() #0 {
entry:
  %slot.0 = alloca ptr, align 8
  %slot.1 = alloca i64, align 8
  %main.result = alloca i64, align 8
  store i64 1, ptr %slot.1, align 4
  %load = load i64, ptr %slot.1, align 4
  store i64 %load, ptr %main.result, align 4
  br label %main.exit

main.exit:                                        ; preds = %entry
  %result = load i64, ptr %main.result, align 4
  ret i64 %result
}

; Function Attrs: nounwind
define i64 @axon.1(i64 %0) #0 {
entry:
  %slot.0 = alloca i64, align 8
  store i64 %0, ptr %slot.0, align 4
  %load = load i64, ptr %slot.0, align 4
  ret i64 %load
}

; Function Attrs: nounwind
define double @axon.2(double %0) #0 {
entry:
  %slot.0 = alloca double, align 8
  store double %0, ptr %slot.0, align 8
  %load = load double, ptr %slot.0, align 8
  ret double %load
}

; Function Attrs: nounwind
define i1 @axon.3(i1 %0) #0 {
entry:
  %slot.0 = alloca i1, align 1
  store i1 %0, ptr %slot.0, align 1
  %load = load i1, ptr %slot.0, align 1
  ret i1 %load
}

attributes #0 = { nounwind }
