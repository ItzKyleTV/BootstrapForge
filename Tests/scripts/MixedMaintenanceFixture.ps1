param([string]$Graph,[string]$Cli,[string]$CMake,[string]$ProcessTest,[string]$Evidence)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$nl=[Environment]::NewLine
$Root=Join-Path $env:TEMP ('bf-mixed-'+[Guid]::NewGuid().ToString('N'));$Root=$Root.Replace('\','/')
New-Item -ItemType Directory "$Root/src","$Root/build/.cmake/api/v1/query","$Root/.bootstrapforge/journals",$Evidence|Out-Null
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$x=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Run($name,$exe,$arguments){$ErrorActionPreference='Continue';$out=& $exe @arguments 2>&1;$rc=$LASTEXITCODE;Raw "$name.log" ($out|Out-String);A ($rc -eq 0) "$name exit=$rc $out"}
Raw CMakeLists.txt (@'
cmake_minimum_required(VERSION 3.28)
project(MixedFixture LANGUAGES CXX)
enable_testing()
add_executable(A)
include(managed-sources.cmake)
configure_file(generated.cpp.in generated.cpp COPYONLY)
set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/generated.cpp" PROPERTIES GENERATED TRUE)
target_sources(A PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated.cpp" external.cpp "$<$<CONFIG:Debug>:debug_extra.cpp>")
target_compile_features(A PRIVATE cxx_std_23)
add_test(NAME ATest COMMAND A)
'@.Replace('\$','$')+$nl)
Raw managed-sources.cmake (("# BootstrapForge managed sources v1","target_sources(A PRIVATE","    src/main.cpp","    src/old.cpp",")","") -join $nl)
Raw generated.cpp.in ("int generated(){return 17;}"+$nl)
Raw external.cpp ("int external(){return 23;}"+$nl)
Raw debug_extra.cpp ("int extra(){return 8;}"+$nl)
Raw src/main.cpp ("int generated(); int external(); int main(){return generated()==17 && external()==23?0:1;}"+$nl)
Raw src/old.cpp ("int old_value(){return 17;}"+$nl)
Raw build/.cmake/api/v1/query/codemodel-v2 ''
function BuildBoth($phase){
 foreach($cfg in @('Release','Debug')){
  Run "$phase-$cfg-build" $CMake @('--build',"$Root/build",'--config',$cfg,'--parallel','2')
  Run "$phase-$cfg-test" (Join-Path (Split-Path $CMake) ctest.exe) @('--test-dir',"$Root/build",'-C',$cfg,'--output-on-failure')
 }
}
Run configure $CMake @('-S',$Root,'-B',"$Root/build",'-G','Visual Studio 17 2022','-A','x64')
BuildBoth before
function SelectPlans($prefix){
 $indexes=@(Get-ChildItem "$Root/build/.cmake/api/v1/reply" -Filter 'index-*.json');A ($indexes.Count -eq 1) 'index count'
 $idx='build/.cmake/api/v1/reply/'+$indexes[0].Name
 $i=Get-Content "$Root/$idx" -Raw|ConvertFrom-Json
 $model='build/.cmake/api/v1/reply/'+$i.reply.'codemodel-v2'.jsonFile
 $m=Get-Content "$Root/$model" -Raw|ConvertFrom-Json
 foreach($cfg in @('Release','Debug')){
  $t=@(($m.configurations|Where-Object name -eq $cfg).targets|Where-Object name -eq A);A ($t.Count -eq 1) 'target'
  $reply='build/.cmake/api/v1/reply/'+$t[0].jsonFile
  $j=Get-Content "$Root/$reply" -Raw|ConvertFrom-Json
  A ($j.name -eq 'A' -and @($j.sources|Where-Object {$_.path -eq 'build/generated.cpp'}).Count -eq 1) 'generated path'
  Save "$prefix-$cfg.json" ([ordered]@{format='managed-cmake-sources-v1';target='A';configuration=$cfg;sourceDirectory='.';sourceRoot='src';fragment=(Ref managed-sources.cmake);buildDirectory='build';index=(Ref $idx);codemodel=(Ref $model);targetReply=(Ref $reply);references=@((Ref CMakeLists.txt),(Ref build/CMakeCache.txt),(Ref generated.cpp.in))})
  Copy-Item "$Root/$reply" "$Evidence/$prefix-$cfg-target.json"
 }
}
function Preserve($p,$generated){[ordered]@{source=(Ref $p);owner=(Ref CMakeLists.txt);generated=$generated}}
function Selection($prefix){
 [ordered]@{format='mixed-maintenance-selection-v1';workspace=$Root.ToLowerInvariant();release=(Ref "$prefix-Release.json");debug=(Ref "$prefix-Debug.json");headers=@();releasePreserved=@((Preserve build/generated.cpp $true),(Preserve external.cpp $false));debugPreserved=@((Preserve build/generated.cpp $true),(Preserve external.cpp $false),(Preserve debug_extra.cpp $false))}
}
function Pack($name,$m,$mode='full',$code=0,$reason=''){
 $p="mixed-$name-selection.json";Save $p $m
 $raw=[string](& $Graph --prepare-mixed-maintenance --workspace $Root --manifest $p --expect-manifest (Digest $p) --mode $mode);$rc=$LASTEXITCODE
 Raw "mixed-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
 A ($rc -eq $code) "$name exit=$rc expected=$code $raw"
 if($reason){A ($r.reason -eq $reason) "reason $name $($r.reason) expected $reason"}
 if(!$code){A ($r.format -eq 'mixed-maintenance-result-v1' -and $r.freshEndpointChecks -eq 2 -and !$r.approvalAuthority -and !$r.workspaceChanged -and !$r.configurationExecuted -and !$r.generatedOwnershipInferred -and !$r.ordinaryManagedExecutionSupported -and $r.requiresFullQualification) 'scope'}
 [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)+1}
}
SelectPlans initial
$m=Selection initial;$r=Pack initial $m;A ($r.data.status -eq 'unchanged' -and $null -eq $r.data.proposal) 'initial'
$raw=[string](& $Graph --reconcile-cmake --workspace $Root --manifest initial-Release.json --expect-manifest (Digest initial-Release.json));$rc=$LASTEXITCODE;Raw exclusive-refusal.json $raw;A ($rc -eq 2) 'legacy exclusive should refuse'
$fixed=@{};foreach($p in @('CMakeLists.txt','generated.cpp.in','build/generated.cpp','external.cpp','debug_extra.cpp')){$fixed[$p]=Digest $p}
Move-Item "$Root/src/old.cpp" "$Evidence/old.cpp"
Raw src/new.cpp ("int new_value(){return 17;}"+$nl)
Raw src/main.cpp ("int generated(); int external(); int new_value(); int main(){return generated()==new_value() && external()==23?0:1;}"+$nl)
$f=Pack delta $m;$c=Pack compact $m summary
A ($f.data.status -eq 'ready_for_native_approval' -and $f.data.added[0] -eq 'src/new.cpp' -and $f.data.removed[0] -eq 'src/old.cpp' -and $f.data.releasePreserved.Count -eq 2 -and $f.data.debugPreserved.Count -eq 3 -and $c.data.planBlake3 -eq $f.data.planBlake3 -and $c.bytes -lt $f.bytes) 'delta'
foreach($k in @('proposal','fullReview','compactReview')){Raw "mixed-$k.bin" $f.data.$k.content;A ((Digest "mixed-$k.bin") -eq $f.data.$k.blake3 -and $c.data.$k.blake3 -eq $f.data.$k.blake3 -and $null -eq $c.data.$k.content) 'transport'}
$save=$m.releasePreserved;$m.releasePreserved=@($save[1]);$r=Pack missing-generated $m summary 2 managed_compile_scope
$m.releasePreserved=@($save[0],$save[1],(Preserve debug_extra.cpp $false));$r=Pack unobserved $m summary 2 mixed_membership_unobserved
$m.releasePreserved=@($save[0],$save[1],(Preserve src/main.cpp $false));$r=Pack managed-overlap $m summary 2 mixed_membership_identity
$m.releasePreserved=@($save[0],$save[0]);$r=Pack duplicate $m summary 2 mixed_membership_identity
$m.releasePreserved=@((Preserve build/generated.cpp $false),$save[1]);$r=Pack wrong-generated $m summary 2 mixed_membership_identity
$m.releasePreserved=$save
$bytes=[IO.File]::ReadAllBytes("$Root/build/generated.cpp")
try{Raw build/generated.cpp ('// drift'+$nl);$r=Pack generated-drift $m summary 2 transaction_reference_changed}finally{[IO.File]::WriteAllBytes("$Root/build/generated.cpp",$bytes)}
$bytes=[IO.File]::ReadAllBytes("$Root/generated.cpp.in")
try{Raw generated.cpp.in ('// drift'+$nl);$r=Pack generator-input-drift $m summary 2 transaction_reference_changed}finally{[IO.File]::WriteAllBytes("$Root/generated.cpp.in",$bytes)}
$r=Pack restored $m;A ($r.data.planBlake3 -eq $f.data.planBlake3) 'restored'
# Native test fixture console approval only.
Run apply-process $ProcessTest @('targeted-fixture',$Cli,$Root,"$Root/mixed-proposal.bin",'mixed.bfjournal',$f.data.planBlake3,'unused','unused',"$Root/apply.json","$Root/stderr.txt")
$a=Get-Content "$Root/apply.json" -Raw|ConvertFrom-Json;A ($a.status -eq 'success' -and $a.recoveryJournal.publication.verified -and $a.recoveryJournal.targetOutcome.changed -eq 1) 'native apply'
$raw=[string](& $Cli journal-inspect --workspace $Root --journal-dir "$Root/.bootstrapforge/journals" --journal-file mixed.bfjournal --json);A ($LASTEXITCODE -eq 0) 'journal';Raw journal.json $raw
$j=$raw|ConvertFrom-Json;A ($j.recoveryInspection.entries[0].state -eq 'proposed' -and $j.recoveryInspection.fingerprint -eq $a.recoveryJournal.fingerprint) 'journal exact'
Run reconfigure $CMake @('-S',$Root,'-B',"$Root/build")
BuildBoth after
SelectPlans final
$r=Pack final (Selection final);A ($r.data.status -eq 'unchanged' -and $null -eq $r.data.proposal) 'final no-op'
foreach($p in $fixed.Keys){A ((Digest $p) -eq $fixed[$p]) "preserved bytes $p"}
Save mixed-analysis.json ([ordered]@{format='wa20c-fixture-v1';workspace=$Root;fullBytes=$f.bytes;compactBytes=$c.bytes;planBlake3=$f.data.planBlake3;proposalBlake3=$f.data.proposal.blake3;releasePreserved=2;debugPreserved=3;refusals=8;nativeApply=1;postApplyTests=2;preservedInputs=$fixed;finalNoop=$true})
Get-ChildItem $Root -File|Copy-Item -Destination $Evidence
Copy-Item "$Root/managed-sources.cmake" "$Evidence/final.cmake"
Copy-Item "$Root/build/generated.cpp" "$Evidence/generated.cpp"
"WA20c mixed fixture=$Root evidence=$Evidence"
