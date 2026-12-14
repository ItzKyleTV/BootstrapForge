param([string]$Graph,[string]$Cli,[string]$CMake,[string]$Evidence)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$nl=[char]10
$root=(Join-Path $env:LOCALAPPDATA ('bf-fresh-build-'+[Guid]::NewGuid().ToString('N'))).Replace('\','/')
$Evidence=Join-Path $Evidence ([Guid]::NewGuid().ToString('N'));New-Item -ItemType Directory $root,$Evidence|Out-Null
$parallelSlots=[Math]::Min(4,[Math]::Max(1,[Environment]::ProcessorCount-1))
"fresh build fixture=$root evidence=$Evidence"
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 35 -Compress)}
function Digest($p,$w=$root){$x=& $Cli stat --workspace $w --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "digest $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
$cm=@'
cmake_minimum_required(VERSION 3.28)
project(FreshBuildFixture LANGUAGES CXX)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)
enable_testing()
foreach(i RANGE 1 6)
 add_library(L${i} STATIC unit${i}.cpp)
 target_compile_features(L${i} PRIVATE cxx_std_23)
endforeach()
add_executable(A main.cpp)
target_link_libraries(A PRIVATE L1 L2 L3 L4 L5 L6)
add_test(NAME ATest COMMAND A)
set_tests_properties(ATest PROPERTIES RUN_SERIAL TRUE)
'@
Raw CMakeLists.txt $cm
$refs=@((Ref CMakeLists.txt))
foreach($i in 1..6){
 Raw "unit$i.cpp" (@'
#include <array>
#include <vector>
#include <map>
#include <string>
#include <algorithm>
#include <numeric>
#include <ranges>
template<int N> constexpr unsigned value() {
    std::array<unsigned,1024> a{};
    for(unsigned j=0;j<a.size();++j) a[j]=(j*N+3)%101;
    return std::accumulate(a.begin(),a.end(),0u);
}
int unitNUMBER(){std::vector<int> v{NUMBER,2,3};std::sort(v.begin(),v.end());return NUMBER+static_cast<int>(value<NUMBER>()%17)+v[0]-v[0];}
'@.Replace('NUMBER',[string]$i))
 $refs+=@(Ref "unit$i.cpp")
}
$decl=(@(1..6|ForEach-Object {"int unit$_();"}) -join $nl)
$sum=(@(1..6|ForEach-Object {"unit$_()"}) -join '+')
$expected=0;foreach($i in 1..6){$s=0;foreach($j in 0..1023){$s+=($j*$i+3)%101};$expected+=$i+$s%17}
Raw main.cpp ($decl+$nl+"int main(){return ($sum)==$($expected)?0:1;}")
$refs+=@(Ref main.cpp)
$ct=Join-Path (Split-Path $CMake) ctest.exe
$m=[ordered]@{format='fresh-build-telemetry-v1';workspace=$root.ToLowerInvariant();buildDirectory='';configuration='Release';cmakePath=$CMake.Replace('\','/');cmakeBlake3=(Digest cmake.exe (Split-Path $CMake));ctestPath=$ct.Replace('\','/');ctestBlake3=(Digest ctest.exe (Split-Path $ct));references=$refs;parallel=1;timeoutMilliseconds=90000;resources=[ordered]@{reservedLogicalProcessors=1;reservedMemoryMiB=2048;memoryMiBPerSlot=512}}
function Trial($name,$cfg,$slots,$code=0,$reason='',$badAuth=$false,$reuse=''){
 $m.configuration=$cfg;$m.parallel=$slots;$m.buildDirectory=if($reuse){$reuse}else{"wa22-build-$name"}
 $p="$name-selection.json";Save $p $m;$h=Digest $p;$auth=if($badAuth){'1'*64}else{$h}
 $raw=[string](& $Graph --run-fresh-build-telemetry --workspace $root --manifest $p --expect-manifest $h --authorize-build $auth);$rc=$LASTEXITCODE;Raw "$name-result.json" $raw;$r=$raw|ConvertFrom-Json
 A ($rc -eq $code) "$name exit=$rc expected=$code $raw"
 if($code){A ($r.reason -eq $reason) "$name refusal $raw";return}
 A ($r.status -eq 'fresh_build_and_tests_observed' -and $r.exclusiveNewDirectoryCreated -and $r.allTestsPassed -and $r.testParallel -eq 1 -and !$r.automaticPromotion -and !$r.completeInputCoverageVerified) 'scope'
 A (($r.stages.name -join ',') -eq 'configure,default_build,inventory_before_tests,all_tests,inventory_after_tests') 'stages'
 foreach($s in $r.stages){A ($s.telemetry.memoryAvailable -and $s.telemetry.peakJobCommitBytes -gt 0 -and $s.telemetry.activeProcesses -eq 0 -and $s.execution.rootExitCode -eq 0) 'telemetry'}
 A ($r.artifacts.Count -eq 1 -and (Digest $r.artifacts[0].path) -eq $r.artifacts[0].blake3) 'artifact'
 & "$root/$($r.artifacts[0].path)";A ($LASTEXITCODE -eq 0) 'semantic replay'
 $b=$r.stages[1];[ordered]@{name=$name;buildDirectory=$m.buildDirectory;slots=$slots;buildMs=$b.execution.wallMilliseconds;configureMs=$r.stages[0].execution.wallMilliseconds;testMs=$r.stages[3].execution.wallMilliseconds;peakCommitBytes=$b.telemetry.peakJobCommitBytes;user100ns=$b.telemetry.totalUser100ns;kernel100ns=$b.telemetry.totalKernel100ns}
}
$results=@()
foreach($cfg in @('Release','Debug')){
 for($i=0;$i -lt 3;$i++){
  $name="$($cfg.ToLower())-$i"
  if($i%2 -eq 0){$a=Trial "$name-serial" $cfg 1;$b=Trial "$name-parallel" $cfg $parallelSlots;$first='serial'}else{$b=Trial "$name-parallel" $cfg $parallelSlots;$a=Trial "$name-serial" $cfg 1;$first='parallel'}
  $results+=@([ordered]@{config=$cfg;pair=$i;first=$first;serial=$a;parallel=$b})
 }
}
Trial auth Release 1 2 fresh_build_authorization $true
Trial existing Release 1 2 fresh_build_destination_exists_or_unavailable $false 'wa22-build-release-0-serial'
$m.resources.reservedLogicalProcessors=256;Trial budget Release 4 2 fresh_build_resource_budget;$m.resources.reservedLogicalProcessors=1
$old=$m.references[0].blake3;$m.references[0].blake3='1'*64;Trial stale Release 1 2 coordination_reference_changed;$m.references[0].blake3=$old
foreach($n in @('auth','budget','stale')){A (!(Test-Path "$root/wa22-build-$n")) 'refusal created directory'}
Save analysis.json ([ordered]@{format='wa22b-fixture-v1';workspace=$root;selectedParallelSlots=$parallelSlots;pairs=$results;refusals=4;expected=$expected;automaticPromotion=$false})
Get-ChildItem $root -File|Copy-Item -Destination $Evidence
'WA22b fresh build experiment passed'
