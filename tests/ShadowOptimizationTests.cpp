// Copyright (c) 2026 Asciimov. SPDX-License-Identifier: GPL-3.0-or-later
#include "ShadowOptimizations.h"
#include "CascadeCadence.h"
#include "StaggeredCadence.h"
#include "ShadowCache.h"
#include "LampCache.h"
#include "CascadeFit.h"
#include "HookTransaction.h"
#include "SunWorkerSite.h"
#include "VrCadence.h"
#include "LabExperiments.h"
#include "DrawCallsReducer.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <cstdlib>
#include <thread>
#include <vector>
namespace {
std::uint64_t checks=0;
void Check(bool value,const char* why) {
    ++checks;if (!value) { std::cerr << "FAILED " << why << '\n';std::exit(1); }
}
bool Inside(const fps::ReceiverFrustum& view,fps::Vec3 p) {
    for (const auto& plane:view.sides) if (fps::SignedDistance(plane,p)<0) return false;
    return true;
}
struct FakePages {
    std::array<int,3> slots{1,1,1};
    int restoreFailures{}, conflict{-1}, rollbackFailure{-1}, restoreCalls{};
    bool prepare{true}, concurrentReplacement{};
    bool Prepare() { return prepare; }
    bool Restore() { ++restoreCalls;return restoreCalls>restoreFailures; }
    bool Replace(std::size_t index) {
        if (static_cast<int>(index)==conflict) { slots[index]=3;return false; }
        slots[index]=2;return true;
    }
    void Rollback(std::size_t index) {
        if (static_cast<int>(index)==rollbackFailure) return;
        if (concurrentReplacement && index==0) slots[index]=3;
        if (slots[index]==2) slots[index]=1;
    }
    bool Owned(std::size_t index) const { return slots[index]==2; }
};
}
int main() {
    using namespace fps;
    {
        // Draw Calls Reducer's startup question (DrawCallsReducer.h): a switch absent from both files is its default (on); either
        // file on counts as on; asked only while the mod is on and one of its three sun shadow features is.
        using dcr::Switch;
        Check(dcr::On(Switch{}) && dcr::On(Switch{1,std::nullopt}) && !dcr::On(Switch{0,std::nullopt}),"its INI alone decides, absent is on");
        Check(dcr::On(Switch{0,1}) && dcr::On(Switch{1,0}) && !dcr::On(Switch{0,0}) && dcr::On(Switch{std::nullopt,0}),
              "without a sync baseline either file on counts as on; a menu 0 can't turn off an absent (default on) INI switch");
        Check(!dcr::On(Switch{0,1,1}) && dcr::On(Switch{1,1,1}) && !dcr::On(Switch{0,0,0}),
              "menu value equal to its baseline: no menu edit pending, its INI decides");
        Check(dcr::On(Switch{0,1,0}) && !dcr::On(Switch{1,0,1}) && !dcr::On(Switch{std::nullopt,0,1}),
              "menu value differing from its baseline: a pending menu edit, which it copies into its INI, decides");
        dcr::State state{};
        Check(dcr::NeedsAsking(state),"its defaults (no files) are asked about");
        for (auto& value:state.sun) value={0,std::nullopt};
        Check(!dcr::NeedsAsking(state),"all three sun shadow features off: not asked");
        state.sun[2]={0,1};
        Check(dcr::NeedsAsking(state),"one feature on in the menu's settings: asked");
        state.enable={0,std::nullopt};
        Check(!dcr::NeedsAsking(state),"Draw Calls Reducer turned off as a whole: not asked");
        Check(!dcr::StandsDownItself({1,0,7,0}) && !dcr::StandsDownItself({1,0,6,9}) && !dcr::StandsDownItself({0,9,9,9}),
              "Draw Calls Reducer before 1.0.8 keeps its sun shadow features beside Faster Shadows: asked");
        Check(dcr::StandsDownItself({1,0,8,0}) && dcr::StandsDownItself({1,0,8,2}) && dcr::StandsDownItself({1,1,0,0}) &&
              dcr::StandsDownItself({2,0,0,0}),"1.0.8 and later turn them off by themselves: not asked");
        state.enable={};
        const auto first=dcr::Fingerprint(100,200,state);
        Check(first==dcr::Fingerprint(100,200,state),"the same files give the same fingerprint");
        Check(first!=dcr::Fingerprint(101,200,state) && first!=dcr::Fingerprint(100,201,state),"another DLL asks again");
        auto changed=state;
        changed.sun[0]={1,std::nullopt};
        Check(first!=dcr::Fingerprint(100,200,changed),"a changed switch asks again");
        changed=state;
        changed.sun[1]={0,0};
        Check(first!=dcr::Fingerprint(100,200,changed),"a switch saved in the menu (absent before) asks again");
        Check(dcr::Quoted(L"C:\\Games\\Bob's Fallout 4")==L"'C:\\Games\\Bob''s Fallout 4'","a single quote doubles inside PowerShell quotes");
        const auto script=dcr::RestartScript(1234,L"D:\\F4\\f4se_loader.exe",L"D:\\F4");
        Check(script==L"Wait-Process -Id 1234 -ErrorAction SilentlyContinue; Start-Sleep -Seconds 2; Start-Process -FilePath "
                     L"'D:\\F4\\f4se_loader.exe' -WorkingDirectory 'D:\\F4'","the helper waits for this game, then starts F4SE's loader");
        Check(script.find(L'"')==std::wstring::npos,"no double quote: the script sits inside one on the command line");
        Check(dcr::question.ends_with(L"Turn them off now?") && dcr::restartLine.starts_with(L"\n\n") &&
              dcr::question.find(L"Its other features keep working.")!=std::wstring_view::npos,"the owner's wording, restart line apart");
    }
    {
        // Lab experiment names (LabExperiments.h): a list selects exactly what it names, an unknown name selects nothing.
        using lab::Experiment;
        const auto bit=[](Experiment e) { return 1u<<static_cast<unsigned>(e); };
        Check(lab::ParseExperiments("")==0,"an empty list selects nothing");
        Check(lab::ParseExperiments("receivermasks")==bit(Experiment::ReceiverMasks),"one name selects one experiment");
        Check(lab::ParseExperiments(" umbra8 , mainbatch,")==(bit(Experiment::UmbraEightJobs)|bit(Experiment::MainViewBatch)),"spaces and a trailing comma are ignored");
        Check(lab::ParseExperiments("umbra8,umbra9")==0,"an unknown name selects none of the list");
        Check(lab::ParseExperiments("sunmemo")==bit(Experiment::SunMemo),"the last name is known");
        Check(lab::experimentNames.size()==static_cast<std::size_t>(Experiment::Count) && lab::experimentNames.size()<=32,"one name per experiment, all in one mask");
        Check(lab::ParseExperiments("lampbudget,lampqueue,lampcoverage")==(bit(Experiment::LampBudget)|bit(Experiment::LampQueue)|bit(Experiment::LampCoverage)) &&
              lab::ParseExperiments("lampcoverage")==bit(Experiment::LampCoverage) && bit(Experiment::LampBudget)==1u<<14 &&
              bit(Experiment::LampCoverage)==1u<<16,"the lamp scheduling experiments come after the earlier ones, which keep their bits");
        Check((LabExperiment&AllOptimizations)==LabExperiment && AllOptimizations==0x7FFFFFFFu,"the lab bit is an accepted option");
        // The base-render pricing probe (claim-drop v2, upper bound): the newest name, its bit after every earlier one.
        Check(lab::ParseExperiments("claimids")==bit(Experiment::ClaimIds) && bit(Experiment::LampActor3D)<bit(Experiment::ClaimIds) &&
              lab::ParseExperiments("lampactor3d,claimids")==(bit(Experiment::LampActor3D)|bit(Experiment::ClaimIds)) &&
              lab::experimentNames[static_cast<std::size_t>(Experiment::ClaimIds)]=="claimids","claimids is a known experiment, last in the list");
        Check((ClaimDropSun|LabExperiment)==(4194304u|1073741824u) && ParallelCascades==16777216u,
              "the claim-drop arm's bit: sun 2^22 (2^23, the removed main view's, stays reserved), lab experiments 2^30");
        // Starfield experiments (sf5): their names, SerialSmall's average and hysteresis, FarSkinned's cascades.
        Check(lab::ParseExperiments("serialsmall,farskinned")==(bit(Experiment::SerialSmall)|bit(Experiment::FarSkinned)) &&
              bit(Experiment::LampCoverage)==1u<<16,"serialsmall and farskinned are known names, after the earlier experiments");
        Check(lab::AverageCost(0,0)==1 && lab::AverageCost(0,1800)==1800 && lab::AverageCost(1000,1800)==1100 && lab::AverageCost(1000,0)==875,
              "the job-time average: the first query sets it, later ones move it by an eighth");
        {
            std::uint32_t average=0;
            for (int i=0;i<200;++i) average=lab::AverageCost(average,2400);
            std::uint32_t falling=average;
            for (int i=0;i<200;++i) falling=lab::AverageCost(falling,300);
            Check(average==2400 && falling>=300 && falling<=307 && lab::AverageCost(5,~0ull)>5,
                  "the average settles on a steady cost, falls to a lower one, and clamps a huge sample");
        }
        Check(!lab::KeepSplit(false,0,1500) && !lab::KeepSplit(true,0,1500) && !lab::KeepSplit(false,1499,1500) && lab::KeepSplit(false,1500,1500) &&
              lab::KeepSplit(true,1125,1500) && !lab::KeepSplit(true,1124,1500) && lab::KeepSplit(false,1,0),
              "a query splits at the minimum and stays split down to three quarters of it; no measurement, no split");
        Check(lab::SkinlessCascade(2,3,-1) && !lab::SkinlessCascade(1,3,-1) && !lab::SkinlessCascade(0,3,-1) && lab::SkinlessCascade(1,2,-1) &&
              !lab::SkinlessCascade(0,2,-1) && !lab::SkinlessCascade(0,1,-1) && lab::SkinlessCascade(3,4,-1) && !lab::SkinlessCascade(3,3,-1),
              "by default only the last cascade leaves skinned casters out, never the nearest or one outside the frame");
        Check(lab::SkinlessCascade(1,3,1) && lab::SkinlessCascade(2,3,1) && !lab::SkinlessCascade(0,3,1) && lab::SkinlessCascade(0,3,0) &&
              !lab::SkinlessCascade(3,3,0) && !lab::SkinlessCascade(2,3,3),
              "an explicit first cascade leaves it and every later one of the frame out");
    }
    {
        // Fallout 76 lab experiments (LabExperiments.h). RainSlice: a kept occlusion map's matrix for a moved main camera equals the one
        // the engine builds from the same occlusion camera, transpose(T(main - occlusion camera) * VP).
        const auto build=[](const float (&vp)[16],float dx,float dy,float dz,float (&out)[16]) {
            const float t[16]{1,0,0,0, 0,1,0,0, 0,0,1,0, dx,dy,dz,1};
            float product[16]{};
            for (int r=0;r<4;++r) for (int c=0;c<4;++c) for (int k=0;k<4;++k) product[r*4+c]+=t[r*4+k]*vp[k*4+c];
            for (int r=0;r<4;++r) for (int c=0;c<4;++c) out[c*4+r]=product[r*4+c];
        };
        const float vp[16]{0.0011f,0.0002f,-0.0003f,0.0f, -0.0001f,0.0012f,0.0004f,0.0f, 0.0003f,-0.0002f,0.00002f,0.0f, 0.1f,-0.2f,0.5f,1.0f};
        float atRender[16]{},now[16]{},shifted[16]{};
        build(vp,120.0f,-40.0f,15.0f,atRender);
        build(vp,120.0f+35.5f,-40.0f-12.25f,15.0f+3.0f,now);
        lab::ShiftOcclusionMatrix(atRender,35.5f,-12.25f,3.0f,shifted);
        bool same=true;
        for (int i=0;i<16;++i) same=same && std::abs(shifted[i]-now[i])<=1e-5f*(1.0f+std::abs(now[i]));
        Check(same,"a kept rain occlusion matrix moved with the camera equals the engine's for the same occlusion camera");
        lab::ShiftOcclusionMatrix(atRender,0.0f,0.0f,0.0f,shifted);
        Check(std::memcmp(shifted,atRender,sizeof(atRender))==0,"an unmoved camera keeps the rendered matrix bit for bit");
        Check(lab::RainSliceDue(0,1) && lab::RainSliceDue(5,0) && !lab::RainSliceDue(0,3) && !lab::RainSliceDue(1,3) && lab::RainSliceDue(2,3),
              "the rain map renders every slice-th frame, and every frame for a slice of 0 or 1");
        // FarNoAlpha: from the given cascade on, or the last one by default.
        Check(!lab::DropAlphaTest(0,3,-1) && !lab::DropAlphaTest(1,3,-1) && lab::DropAlphaTest(2,3,-1),"by default only the last cascade drops alpha testing");
        Check(!lab::DropAlphaTest(0,3,1) && lab::DropAlphaTest(1,3,1) && lab::DropAlphaTest(2,3,1),"a given first cascade and those after it drop alpha testing");
        Check(!lab::DropAlphaTest(3,3,0) && !lab::DropAlphaTest(0,0,-1) && !lab::DropAlphaTest(0,1,-1),
              "no cascade outside the light's count drops it, nor a single cascade by default");
        // LampMovers and CascadeCasters: a geometry is under the set when its parent chain reaches one of its roots.
        struct Node { const Node* parent; };
        const Node root{nullptr}, child{&root}, leaf{&child}, other{nullptr}, stray{&other};
        lab::RootSet set;
        set.Add(&root);
        set.Add(&root);
        set.Seal();
        Check(set.roots.size()==1 && set.Under(&leaf) && set.Find(&leaf)==&root && set.Under(&root) && !set.Under(&stray) &&
              !set.Under<Node>(nullptr),"a geometry under a listed root is found, one under another root is not");
        Check(!set.Under(&leaf,2),"the parent walk stops after its hop limit");
        // CascadeCasters: each job's masks pair with its casters; a list that does not pair up refuses them all.
        std::array<std::uint8_t,8> maskOf{};
        const std::int32_t indices[]{3,5,3}, masks[]{1,4,2};
        Check(lab::MergeCascadeMasks(indices,3,masks,3,maskOf.data(),8) && maskOf[3]==3 && maskOf[5]==4 && maskOf[0]==0,
              "a caster's cascade bits are the union over the jobs that found it");
        Check(!lab::MergeCascadeMasks(indices,3,masks,2,maskOf.data(),8),"lists of different lengths refuse the masks");
        const std::int32_t outside[]{9};
        Check(!lab::MergeCascadeMasks(outside,1,masks,1,maskOf.data(),8),"an index past the object count refuses the masks");
        {
            // CascadeCasters: the box handed to Umbra is the walk's planes (NiFrustumPlanes order near, far, left, right, top, bottom,
            // inside where normal . p - constant >= 0); an inactive plane opens its side; anything not an orthographic box is refused.
            const float x0=-300,x1=500,y0=1000,y1=1600,z0=-50,z1=4000;
            float box[6][4]{{0,0,1,z0},{0,0,-1,-z1},{1,0,0,x0},{-1,0,0,-x1},{0,-1,0,-y1},{0,1,0,y0}};
            float clip[16]{};
            Check(lab::OrthoClipMatrix(box,0x3F,0.0f,1.0e6f,clip),"an orthographic box makes a clip matrix");
            bool agrees=true;
            std::mt19937 random(76);
            std::uniform_real_distribution<float> spread(-2000.0f,6000.0f);
            for (int i=0;i<20000;++i) {
                const float x=spread(random),y=spread(random),z=spread(random);
                if (std::abs(x-x0)<0.5f || std::abs(x-x1)<0.5f || std::abs(y-y0)<0.5f || std::abs(y-y1)<0.5f || std::abs(z-z0)<0.5f || std::abs(z-z1)<0.5f)
                    continue;  // too close to a face for float rounding
                agrees=agrees && lab::InsideClip(clip,x,y,z)==lab::InsidePlanes(box,0x3F,x,y,z,0.0f);
            }
            Check(agrees,"the clip matrix keeps exactly the points the six planes keep");
            Check(lab::OrthoClipMatrix(box,0x3E,0.0f,1.0e6f,clip) && lab::InsideClip(clip,0,1300,z0-50000.0f) && !lab::InsideClip(clip,0,1300,z1+10.0f) &&
                  lab::InsidePlanes(box,0x3E,0,1300,z0-50000.0f,0.0f),"an inactive near plane opens the light's side, the far plane still cuts");
            Check(lab::OrthoClipMatrix(box,0x3F,8.0f,1.0e6f,clip) && lab::InsideClip(clip,x1+7.0f,1300,100) && !lab::InsideClip(clip,x1+9.0f,1300,100),
                  "the margin widens every side by its amount");
            float copied[6][4]{};
            std::memcpy(copied,box,sizeof(box));
            std::memcpy(copied[0],box[1],sizeof(box[1]));  // UpdateCamerasI: DisablePlane(0), SetPlane(0, far plane)
            Check(lab::OrthoClipMatrix(copied,0x3E,0.0f,1.0e6f,clip) && lab::InsideClip(clip,0,1300,z0-50000.0f) && !lab::InsideClip(clip,0,1300,z1+10.0f),
                  "the engine's cascade planes (near disabled, the far plane copied over it) open the light's side");
            Check(lab::OrthoClipMatrix(copied,0x3F,0.0f,1.0e6f,clip) && lab::InsideClip(clip,0,1300,z0-50000.0f) && !lab::InsideClip(clip,0,1300,z1+10.0f),
                  "the far plane twice, both active, still cuts one side only");
            float flipped[6][4]{};
            for (int p=0;p<6;++p) for (int k=0;k<4;++k) flipped[p][k]=-box[p][k];
            Check(!lab::OrthoClipMatrix(flipped,0x3F,0.0f,1.0e6f,clip),"planes facing outward are refused");
            float tilted[6][4]{};
            std::memcpy(tilted,box,sizeof(box));
            tilted[3][1]=0.2f;
            Check(!lab::OrthoClipMatrix(tilted,0x3F,0.0f,1.0e6f,clip) && !lab::OrthoClipMatrix(box,0x3C,0.0f,1.0e6f,clip),
                  "a pair that is not parallel, or one with neither plane active, is refused");
        }
        const auto bit=[](lab::Experiment e) { return 1u<<static_cast<unsigned>(e); };
        Check(lab::ParseExperiments("cascadecasters,rainslice,lampmovers,farnoalpha")==
                  (bit(lab::Experiment::CascadeCasters)|bit(lab::Experiment::RainSlice)|bit(lab::Experiment::LampMovers)|bit(lab::Experiment::FarNoAlpha)) &&
              bit(lab::Experiment::CascadeCasters)==1u<<20 && bit(lab::Experiment::FarNoAlpha)==1u<<23,
              "the Fallout 76 experiments are named, after the earlier ones");
        // The experiments that ship on (1.0.8): on unless a lab launch names them, then switched by the lab bit alone.
        const auto saved=lab::selectedExperiments.load();
        lab::selectedExperiments.store(0);
        Check(lab::Promoted(lab::Experiment::RainSlice,0,LabExperiment) && lab::Promoted(lab::Experiment::QueryJobs,LabExperiment,LabExperiment),
              "a shipped experiment runs whatever the lab bit when no launch names it");
        lab::selectedExperiments.store(lab::ParseExperiments("rainslice"));
        Check(!lab::Promoted(lab::Experiment::RainSlice,AllOptimizations&~LabExperiment,LabExperiment) &&
              lab::Promoted(lab::Experiment::RainSlice,LabExperiment,LabExperiment) &&
              lab::Promoted(lab::Experiment::LampSlices,0,LabExperiment),
              "named, it follows the lab bit; the ones not named stay on");
        // IsolateWorkerPrevis (2026-11-18): QEnabled and SetTempDisabled as 1.10.163 and 1.11.240 have them (verify_port reads them
        // from the executables; Ghidra Combined names them on all five desktop builds).
        {
            const auto hex=[](std::string_view text) {
                std::vector<std::uint8_t> out;
                for (std::size_t i=0;i+1<text.size();i+=2) out.push_back(static_cast<std::uint8_t>(std::stoi(std::string(text.substr(i,2)),nullptr,16)));
                return out;
            };
            const auto ogQuery=hex("803d5184f103007415803d50da0b0100740c803d4084f103007503b001c332c0c3");
            const auto ogSet=hex("803dd183f10300880dcc83f103");
            lab::PrevisSwitch og{};
            Check(lab::ParsePrevisSwitch(ogQuery.data(),ogSet.data(),0x2809E30,og) && og.want==0x6722288 && og.ini==0x38C7890 &&
                  og.temp==0x6722289,"1.10.163: bWantEnabled, the INI value and bTempDisabled, which SetTempDisabled writes");
            const auto aeQuery=hex("803d2901cb01007415803d8891de0000740c803d1801cb01007503b001c332c0c3");
            const auto aeSet=hex("803da900cb0100880da400cb01");
            lab::PrevisSwitch ae{};
            Check(lab::ParsePrevisSwitch(aeQuery.data(),aeSet.data(),0x21AE520,ae) && ae.want==0x3E5E650 && ae.temp==0x3E5E651,
                  "1.11.240: the same function at its own addresses");
            auto otherByte=ogSet;
            otherByte[9]^=1;  // SetTempDisabled writing another byte than QEnabled's third
            auto patched=ogQuery;
            patched[0]=0xE9;  // another mod's jump at QEnabled's entry
            Check(!lab::ParsePrevisSwitch(ogQuery.data(),otherByte.data(),0x2809E30,og) && !lab::ParsePrevisSwitch(patched.data(),ogSet.data(),0x2809E30,og),
                  "a rewritten QEnabled or another SetTempDisabled is refused");
        }
        // Lab GpuBoundLamps (2026-11-18): the name, the detector's hysteresis and the interval stretch.
        Check(lab::ParseExperiments("gpulamps")==bit(lab::Experiment::GpuBoundLamps) && bit(lab::Experiment::SunSlide)<bit(lab::Experiment::GpuBoundLamps),
              "gpulamps is a known experiment, after sunslide");
        {
            GpuBoundDetector cpu, gpu, near;
            for (int frame=0;frame<64;++frame) { cpu.Sample(0.3,7.0); gpu.Sample(12.0,20.0); }
            Check(!cpu.bound && gpu.bound,"a CPU-bound frame (Present 0.3 of 7 ms) stays off, a GPU-bound one (12 of 20 ms) engages");
            for (int frame=0;frame<64;++frame) gpu.Sample(2.0,10.0);
            Check(gpu.bound,"between the release and engage shares it holds");
            for (int frame=0;frame<64;++frame) gpu.Sample(0.5,10.0);
            Check(!gpu.bound,"under the release share it lets go");
            near.Sample(30.0,20.0);
            near.Sample(1.0,300.0);
            Check(near.frameMs==0.0 && !near.bound,"a wait longer than the frame or a long hitch is no sample");
            LampRules stretched{};
            stretched.interval=4;
            stretched.stillInterval=16;
            LampHistory moving{};
            moving.movers=true;
            LampHistory still{};
            still.movers=false;  // a LampHistory starts as moving
            Check(LampInterval(moving,stretched)==4 && LampInterval(still,stretched)==16,"no stretch: the configured intervals");
            stretched.gpuStretch=2;
            Check(LampInterval(moving,stretched)==8 && LampInterval(still,stretched)==32,"GPU-bound: twice as long");
            stretched.gpuStretch=8;
            Check(LampInterval(still,stretched)==stretched.maxAgeFrames,"never past the age cap");
        }
        // SunSlideTolerance (2026-11-18): promoted from the lab's sunslide, which keeps its name and bit for A/B launches.
        lab::selectedExperiments.store(0);
        Check(lab::Promoted(lab::Experiment::SunSlide,AllOptimizations&~LabExperiment,LabExperiment),"the sun-slide tolerance runs by default");
        lab::selectedExperiments.store(lab::ParseExperiments("sunslide"));
        Check(lab::selectedExperiments.load()==bit(lab::Experiment::SunSlide) &&
              !lab::Promoted(lab::Experiment::SunSlide,AllOptimizations&~LabExperiment,LabExperiment) &&
              lab::Promoted(lab::Experiment::SunSlide,LabExperiment,LabExperiment),"a launch naming sunslide switches it with the lab bit");
        lab::selectedExperiments.store(saved);
        // Its gate: only with the tolerance bit, CadenceMaxSunTurn=0 (automatic) and the INI switch, and only while no rule
        // before it (Sun Shadow Sync Fix, a positive CadenceMaxSunTurn, a slowed or a smoothed sun) has set a limit.
        const float limited=std::cos(0.05f*0.017453292519943295f);
        Check(SunSlideApplies(true,true,true,1.0f),"CadenceMaxSunTurn=0 with nothing else: the game's slides wait");
        Check(!SunSlideApplies(false,true,true,1.0f),"without the tolerance bit (the lab's exact arm) the sun compares exactly");
        Check(!SunSlideApplies(true,false,true,1.0f),"CadenceMaxSunTurn=-1 keeps every sun compare exact");
        Check(!SunSlideApplies(true,true,false,1.0f),"SunSlideTolerance=0 turns it off");
        Check(!SunSlideApplies(true,true,true,limited) && !SunSlideApplies(true,true,true,std::cos(0.5f*0.017453292519943295f)),
              "a limit set before (Sun Shadow Sync Fix, a positive CadenceMaxSunTurn, a slowed or smoothed sun) keeps priority");
    }
    {
        // A followed object turning in place (1.0.8): a degree about the vertical axis counts, rounding noise does not.
        const std::array<float,9> still{1,0,0, 0,1,0, 0,0,1};
        const float c=std::cos(0.0174533f), s=std::sin(0.0174533f);
        const std::array<float,9> degree{c,-s,0, s,c,0, 0,0,1};
        std::array<float,9> noise=still; noise[1]=1e-4f; noise[3]=-1e-4f;
        std::array<float,9> broken=still; broken[4]=std::numeric_limits<float>::quiet_NaN();
        Check(!LampTurned(still,still,0.002f),"an unturned object keeps the copy");
        Check(LampTurned(still,degree,0.002f),"a degree of turn redraws the lamp");
        Check(!LampTurned(still,noise,0.002f),"rounding noise keeps the copy");
        Check(LampTurned(still,broken,0.002f),"a NaN rotation redraws the lamp");
    }
    {
        // ReceiverMasks (LabExperiments.h): the slices cover every receiver box once, and boxes rasterized into private grids that
        // start at zero, merged by per-cell max, give the native mask cell for cell. The model rasterizer does what
        // Umbra::ReceiverMask::addAABB does to its 128x128 uint16 grid: every covered cell becomes max(cell, depth).
        struct Box { int x0, y0, x1, y1; std::uint16_t depth; };
        constexpr std::size_t side=128, cells=side*side;
        const auto raise=[](std::vector<std::uint16_t>& grid,const Box& box) {
            for (int y=box.y0;y<box.y1;++y)
                for (int x=box.x0;x<box.x1;++x) {
                    auto& cell=grid[static_cast<std::size_t>(y)*side+static_cast<std::size_t>(x)];
                    cell=std::max(cell,box.depth);
                }
        };
        std::mt19937 random(20261111);
        const auto coordinate=[&random](int limit) { return static_cast<int>(random()%static_cast<unsigned>(limit+1)); };
        for (const std::size_t count:{std::size_t{0},std::size_t{1},std::size_t{2},std::size_t{3},std::size_t{5},std::size_t{255},
                                      std::size_t{256},std::size_t{257},std::size_t{1001}}) {
            std::size_t covered=0;
            for (std::size_t part=0;part<3;++part) {
                const auto begin=lab::SliceBegin(count,3,part), end=lab::SliceBegin(count,3,part+1);
                Check(begin<=end && end-begin<=count/3+1 && end-begin>=count/3,"receiver slices are in order and differ by at most one box");
                covered+=end-begin;
            }
            Check(lab::SliceBegin(count,3,0)==0 && lab::SliceBegin(count,3,3)==count && covered==count,"receiver slices cover every box once");
            std::vector<Box> boxes(count);
            for (auto& box:boxes) {
                const int x0=coordinate(127),y0=coordinate(127);
                box={x0,y0,x0+coordinate(128-x0),y0+coordinate(128-y0),static_cast<std::uint16_t>(random()%65536u)};
            }
            std::vector<std::uint16_t> initial(cells);
            for (auto& cell:initial) cell=static_cast<std::uint16_t>(random()%4u ? 0u : random()%65536u);
            auto native=initial;
            for (const auto& box:boxes) raise(native,box);
            // Two helpers draw slices 0 and 1 into zeroed private grids, the caller slice 2 in place, then the merges.
            auto split=initial;
            std::vector<std::uint16_t> first(cells,0),second(cells,0);
            for (std::size_t i=lab::SliceBegin(count,3,2);i<count;++i) raise(split,boxes[i]);
            for (std::size_t i=0;i<lab::SliceBegin(count,3,1);++i) raise(first,boxes[i]);
            for (std::size_t i=lab::SliceBegin(count,3,1);i<lab::SliceBegin(count,3,2);++i) raise(second,boxes[i]);
            lab::MergeMaxU16(split.data(),second.data(),cells);
            lab::MergeMaxU16(split.data(),first.data(),cells);
            Check(split==native,"private receiver grids merged by max give the native mask");
            // A slice no helper started is drawn by the caller in place: the same mask.
            auto taken=initial;
            for (std::size_t i=lab::SliceBegin(count,3,2);i<count;++i) raise(taken,boxes[i]);
            for (std::size_t i=0;i<lab::SliceBegin(count,3,1);++i) raise(taken,boxes[i]);
            lab::MergeMaxU16(taken.data(),second.data(),cells);
            Check(taken==native,"a slice the caller takes back gives the native mask too");
        }
        // The merge's vector body and its scalar tail (odd lengths) agree with a plain max, including the extremes.
        for (const std::size_t length:{std::size_t{0},std::size_t{1},std::size_t{7},std::size_t{8},std::size_t{9},std::size_t{31}}) {
            std::vector<std::uint16_t> a(length),b(length);
            for (std::size_t i=0;i<length;++i) {
                a[i]=static_cast<std::uint16_t>(i%3==0 ? 0xFFFF : random()%65536u);
                b[i]=static_cast<std::uint16_t>(i%4==1 ? 0xFFFF : random()%65536u);
            }
            auto merged=a;
            lab::MergeMaxU16(merged.data(),b.data(),length);
            bool same=true;
            for (std::size_t i=0;i<length;++i) same=same && merged[i]==std::max(a[i],b[i]);
            Check(same,"the unsigned 16-bit max merge matches std::max at every length");
        }
        Check(lab::SliceBegin(10,0,1)==0,"no parts: no slice");
        // UmbraEightJobs: Umbra takes 1 to 16 jobs; the 4 native contexts (0-3) and ours (4-7) are all valid indices of 8.
        bool eight=true;
        for (int job=0;job<8;++job) eight=eight && lab::UmbraJobsValid(job,8);
        Check(eight && lab::UmbraJobsValid(3,4) && !lab::UmbraJobsValid(8,8) && !lab::UmbraJobsValid(-1,8) &&
              !lab::UmbraJobsValid(0,17) && !lab::UmbraJobsValid(0,0) && lab::UmbraJobsValid(15,16),
              "Umbra job indices: 8 jobs are within what queryPortalVisibility accepts");
        // The self-check's bit comparison counts each side and each side's extras, ignoring bits past the last object.
        const std::uint32_t mine[2]{0b1011u,0xFFFFFFFFu}, theirs[2]{0b0110u,0x0000000Fu};
        const auto difference=lab::CompareBits(mine,theirs,36);
        Check(difference.first==3+4 && difference.second==2+4 && difference.onlyFirst==2 && difference.onlySecond==1,
              "visibility bits compare per object, bits past the count ignored");
        const auto whole=lab::CompareBits(mine,mine,64);
        Check(whole.first==35 && whole.onlyFirst==0 && whole.onlySecond==0 && lab::CompareBits(nullptr,mine,8).first==0,
              "identical bit arrays differ nowhere; a missing array compares as empty");
    }
    {
        // Dynamic-query lab experiments (LabExperiments.h): the engine byte patterns, the shared cursor's claims (probe, chunkworker,
        // queryjobs), the callback filter (no false negatives) and the visible list's word scan (the engine's result).
        const std::uint8_t code[]{0x48,0x89,0x5C,0x24,0x10,0xE8,0x01,0x02,0x03,0x04};
        Check(lab::MatchesPattern(code,"48895c2410e8????????") && lab::MatchesPattern(code,"48895C24") && !lab::MatchesPattern(code,"48895c2411") &&
              !lab::MatchesPattern(code,"48895") && !lab::MatchesPattern(code,"zz") && !lab::MatchesPattern(code,"") && !lab::MatchesPattern(code,"4?"),
              "byte patterns match hex pairs and ?? wildcards and refuse malformed text");
        Check(lab::PatternBytes("48895c2410e8????????")==10,"a pattern's length in bytes");
        Check(lab::ParseExperiments("queryjobs,callbackfilter")==((1u<<static_cast<unsigned>(lab::Experiment::QueryJobs))|
              (1u<<static_cast<unsigned>(lab::Experiment::CallbackFilter))),"queryjobs is a known experiment name");
        Check(lab::ClaimEnd(10,4,12)==12 && lab::ClaimEnd(4,4,12)==8 && lab::ClaimEnd(12,4,12)==12 && lab::ClaimEnd(0,1,1)==1 &&
              lab::ClaimEnd(0xFFFFFFF0u,32,0xFFFFFFFFu)==0xFFFFFFFFu,"a claim ends at the record count, without overflow");
        // The later builds' JobData as their static initializer constructs it: all zero but the two task lists' tail pointers, which
        // point at their heads (+0x08 at +0x00, +0x40 at +0x38); nothing written past its 0xA0 bytes.
        {
            alignas(16) std::array<std::byte,lab::queryJobDataBytes+16> buffer{};
            buffer.fill(std::byte{0xCD});
            std::byte* const data=buffer.data();
            lab::ConstructQueryJobData(data);
            std::byte* adds{};
            std::byte* removals{};
            std::memcpy(&adds,data+0x08,sizeof(adds));
            std::memcpy(&removals,data+0x40,sizeof(removals));
            bool zero=true;
            for (std::size_t i=0;i<lab::queryJobDataBytes;++i)
                if ((i<0x08 || i>=0x10) && (i<0x40 || i>=0x48)) zero=zero && data[i]==std::byte{0};
            bool untouched=true;
            for (std::size_t i=lab::queryJobDataBytes;i<buffer.size();++i) untouched=untouched && buffer[i]==std::byte{0xCD};
            Check(adds==data && removals==data+0x38 && zero && untouched && lab::queryJobDataBytes==0xA0,
                  "a later-build query JobData is constructed with only its two list tail pointers set");
            // Reset's array part: a size is zeroed only when its array has storage; nothing else changes.
            const std::uint32_t size=17;
            std::memcpy(data+0x80,&size,sizeof(size));
            std::memcpy(data+0x98,&size,sizeof(size));
            void* const storage=data;
            std::memcpy(data+0x70,&storage,sizeof(storage));
            auto before=buffer;
            lab::ClearQueryJobDataArrays(data);
            std::uint32_t records{},bounds{};
            std::memcpy(&records,data+0x80,sizeof(records));
            std::memcpy(&bounds,data+0x98,sizeof(bounds));
            std::memcpy(before.data()+0x80,data+0x80,sizeof(records));
            Check(records==0 && bounds==17 && before==buffer,"Reset empties the records array that has storage and leaves the bounds without");
            std::memcpy(data+0x88,&storage,sizeof(storage));
            lab::ClearQueryJobDataArrays(data);
            std::memcpy(&bounds,data+0x98,sizeof(bounds));
            Check(bounds==0,"Reset empties the bounds array once it has storage");
        }
        // Six participants on one cursor, half taking 1 record and half 4 per step: every record exactly once.
        for (const std::uint32_t count:{0u,1u,3u,4u,5u,257u,4099u}) {
            std::atomic<std::uint32_t> cursor{0};
            std::vector<std::atomic<std::uint32_t>> seen(count);
            std::vector<std::thread> participants;
            for (int t=0;t<6;++t) participants.emplace_back([&,t] {
                const std::uint32_t chunk=t%2 ? 4u : 1u;
                for (;;) {
                    const auto first=cursor.fetch_add(chunk);
                    if (first>=count) break;
                    for (auto i=first,end=lab::ClaimEnd(first,chunk,count);i<end;++i) seen[i].fetch_add(1);
                }
            });
            for (auto& participant:participants) participant.join();
            bool once=true;
            for (const auto& times:seen) once=once && times.load()==1;
            Check(once,"query participants with mixed chunk sizes run every record exactly once");
        }
        // The callback filter holds every key it was given, at any load, with few false positives at the map's usual size.
        std::mt19937_64 keys(20261111);
        const auto pointer=[&keys] { return static_cast<std::uintptr_t>(keys()&0x00007FFFFFFFFFF0ull); };
        for (const std::size_t size:{std::size_t{0},std::size_t{1},std::size_t{100},std::size_t{500},std::size_t{4096}}) {
            lab::KeyFilter filter;
            std::vector<std::uintptr_t> held(size);
            for (auto& key:held) {
                key=pointer();
                filter.Add(key);
            }
            bool all=true;
            for (const auto key:held) all=all && filter.MayContain(key);
            Check(all,"the callback filter has no false negatives");
            if (size==500) {
                std::size_t positives=0;
                for (int i=0;i<100000;++i) positives+=filter.MayContain(pointer()) ? 1u : 0u;
                Check(positives<5000,"under 5% false positives with 500 random keys");
            }
        }
        {
            // Heap-like neighbours: objects 0x150 bytes apart, every other one in the map.
            lab::KeyFilter filter;
            for (std::uintptr_t i=0;i<1000;i+=2) filter.Add(0x1F2A0000000+i*0x150);
            std::size_t held=0,positives=0;
            for (std::uintptr_t i=0;i<1000;++i) {
                const bool may=filter.MayContain(0x1F2A0000000+i*0x150);
                if (i%2==0) held+=may ? 1u : 0u; else positives+=may ? 1u : 0u;
            }
            Check(held==500 && positives<25,"neighbouring heap pointers: all held, under 5% false positives");
            lab::KeyFilter empty;
            Check(!empty.MayContain(0x1F2A0000000),"an empty filter holds nothing");
        }
        {
            // A BSTScatterTable model: 64 slots of 0x20 bytes, key at +0, next at +0x18 (0 free, else a slot or the end marker).
            constexpr std::uint32_t slots=64;
            constexpr std::uintptr_t marker=0xDEADBEEF;
            std::vector<std::byte> table(slots*0x20);
            const auto at=[&table](std::uint32_t slot) { return table.data()+static_cast<std::size_t>(slot)*0x20; };
            const auto next=[&at](std::uint32_t slot) { std::uintptr_t link; std::memcpy(&link,at(slot)+0x18,sizeof(link)); return link; };
            const auto put=[&at](std::uint32_t slot,std::uintptr_t key,std::uintptr_t link) {
                std::memcpy(at(slot),&key,sizeof(key));
                std::memcpy(at(slot)+0x18,&link,sizeof(link));
            };
            std::vector<std::uintptr_t> stored;
            std::uint32_t spare=slots;
            for (std::uintptr_t i=1;i<=48;++i) {
                const std::uintptr_t key=0x7FF000000000+i*0x150;
                const auto home=static_cast<std::uint32_t>((key>>4)%slots);
                if (!next(home)) {
                    put(home,key,marker);
                    stored.push_back(key);
                    continue;
                }
                while (spare>0 && next(spare-1)) --spare;
                if (!spare) break;
                const auto slot=--spare;
                auto tail=home;
                while (next(tail)!=marker) tail=static_cast<std::uint32_t>((next(tail)-reinterpret_cast<std::uintptr_t>(table.data()))/0x20);
                put(slot,key,marker);
                const auto link=reinterpret_cast<std::uintptr_t>(at(slot));
                std::memcpy(at(tail)+0x18,&link,sizeof(link));
                stored.push_back(key);
            }
            lab::KeyFilter filter;
            Check(lab::AddTableKeys(filter,table.data(),slots,marker,0x20,0x18),"a well-formed table scans");
            bool all=true;
            for (const auto key:stored) all=all && filter.MayContain(key);
            Check(all && stored.size()>=40,"every key of the table, chained or not, is in the filter");
            std::uint32_t occupied=0;
            while (!next(occupied)) ++occupied;
            const auto saved=next(occupied);
            const std::uintptr_t outside=reinterpret_cast<std::uintptr_t>(table.data())+slots*0x20, inside=reinterpret_cast<std::uintptr_t>(table.data())+0x21;
            put(occupied,0,outside);
            lab::KeyFilter rejected;
            Check(!lab::AddTableKeys(rejected,table.data(),slots,marker,0x20,0x18),"a chain pointer past the slots refuses the scan");
            put(occupied,0,inside);
            Check(!lab::AddTableKeys(rejected,table.data(),slots,marker,0x20,0x18),"a chain pointer between slots refuses the scan");
            put(occupied,0,saved);
            Check(lab::AddTableKeys(rejected,table.data(),slots,marker,0x20,0x18),"the repaired table scans again");
        }
        // VisibleList: with room, the word scan appends exactly what DoQuery's getSize/setSize/getSize/getPtr calls append.
        const auto engine=[](const std::vector<std::uint32_t>& bits,std::int32_t start,std::int32_t count,std::vector<std::int32_t>& data,
                             std::int32_t capacity,std::int32_t size) {
            for (auto i=start;i<count;++i) {
                if (!((bits[static_cast<std::size_t>(i>>5)]>>(i&31))&1u)) continue;
                size=std::min(capacity,size)+1;
                data[static_cast<std::size_t>(std::min(capacity,size)-1)]=i;
            }
            return size;
        };
        std::mt19937 random(1111);
        bool same=true;
        for (int round=0;round<2000 && same;++round) {
            const auto count=static_cast<std::int32_t>(random()%300);
            std::vector<std::uint32_t> bits(static_cast<std::size_t>(count/32+2));
            const auto density=random()%4;
            for (auto& word:bits) word=density==0 ? 0u : density==1 ? ~0u : density==2 ? static_cast<std::uint32_t>(random()&random()) : static_cast<std::uint32_t>(random());
            const auto start=static_cast<std::int32_t>(random()%static_cast<std::uint32_t>(count+1));
            const auto size=static_cast<std::int32_t>(random()%5);
            const auto capacity=size+(count-start)+static_cast<std::int32_t>(random()%3);
            std::vector<std::int32_t> fast(static_cast<std::size_t>(capacity)+1,-7),slow=fast;
            const auto scanned=lab::AppendSetBits(bits.data(),start,count,fast.data(),size);
            same=scanned==engine(bits,start,count,slow,capacity,size) && fast==slow;
        }
        Check(same,"the visible list's word scan appends what the engine's calls append");
        Check(lab::AppendSetBits(nullptr,5,5,nullptr,3)==3 && lab::AppendSetBits(nullptr,-1,5,nullptr,3)==3,"nothing to scan: the size stays");
        const std::uint32_t full[2]{0xFFFFFFFFu,0xFFFFFFFFu};
        std::int32_t out[64]{};
        Check(lab::AppendSetBits(full,30,34,out,0)==4 && out[0]==30 && out[3]==33,"the scan crosses a word boundary and stops at the count");
    }
    {
        // BSUtilityShader::CreateCommandBuffer's shader map lookups, bytes from Ghidra Combined: 1.11.240 (rva 22421d0, from
        // +0xd0) and OG (rva 28bbb10, from +0xf8). The deferred build's missing variant check rests on these (sunworker::variants).
        const auto bytes = [](std::string_view hex) {
            std::vector<std::uint8_t> out;
            for (std::size_t i = 0; i+1 < hex.size(); i += 2) out.push_back(static_cast<std::uint8_t>(std::stoul(std::string(hex.substr(i, 2)), nullptr, 16)));
            return out;
        };
        const auto place = [](const std::vector<std::uint8_t>& code, std::size_t at) {
            std::vector<std::uint8_t> function(0x200, 0xCC);
            std::copy(code.begin(), code.end(), function.begin()+static_cast<std::ptrdiff_t>(at));
            return function;
        };
        const auto ae = place(bytes("e81b5403008bce8bf8e822540300498d4e208985f82200004c89642438ff159de01f00498b86c00000004885c07443418b96a4000000"
            "ffca4823d748c1e2044803d0742e4c3962087428660f1f440000488b0239387414488b52084885d27412493b96b000000075e7eb074885d24c0f45e8"
            "498d4e20ff154ce01f00498d4e48ff153ae01f004d8b86500100004d85c0744b418b8e340100008b95f8220000ffc94823ca48c1e1044903c87430"
            "4c396108742a488b0139107414488b49084885c9741a493b8e4001000075e7eb0f4885c9498bd4480f45d04889542438498d4e48ff15e1df1f00f7"),
            kShaderMapSiteLater);
        const auto og = place(bytes("e883fd0500418bce8bd8e889fd0500448bc0498b47484885c0743d418b572cffca4823d348c1e2044803d0742b48397208742"
            "50f1f440000488b0239187411488b52084885d27410493b573875eaeb084c8be84885d275074c8badf0220000498b97d80000004c896c24404885d2"
            "743c418b8fbc000000ffc94923c848c1e1044803ca7427483971087421488b014439007414488b49084885c97410493b8fc800000075e6eb05"),
            kShaderMapSiteOg);
        const auto a = DecodeShaderMapSite(ae.data(), 0x22421d0), o = DecodeShaderMapSite(og.data(), 0x28bbb10);
        Check(a && a->vertexId == 0x22776c0 && a->pixelId == 0x22776d0 && a->enterSlot == 0x2440360 && a->leaveSlot == 0x2440368 &&
            a->vertex.entries == 0xC0 && a->vertex.capacity == 0xA4 && a->vertex.end == 0xB0 && a->pixel.entries == 0x150 &&
            a->pixel.capacity == 0x134 && a->pixel.end == 0x140 && a->vertexLock == 0x20 && a->pixelLock == 0x48,
            "1.11.240 CreateCommandBuffer decodes its id functions, maps and lock imports");
        Check(o && o->vertexId == 0x291b990 && o->pixelId == 0x291b9a0 && !o->enterSlot && o->vertex.entries == 0x48 &&
            o->vertex.capacity == 0x2C && o->vertex.end == 0x38 && o->pixel.entries == 0xD8 && o->pixel.capacity == 0xBC && o->pixel.end == 0xC8,
            "OG CreateCommandBuffer decodes its id functions and unlocked maps");
        auto changed = ae;
        changed[kShaderMapSiteLater+0x30] ^= 1;
        Check(!DecodeShaderMapSite(changed.data(), 0x22421d0) && !DecodeShaderMapSite(std::vector<std::uint8_t>(0x200, 0x90).data(), 0),
            "other code decodes to nothing: the check is left out");
        auto unpaired = ae;
        unpaired[kShaderMapSiteLater+227+2] ^= 0x10;
        Check(!DecodeShaderMapSite(unpaired.data(), 0x22421d0), "lock calls that are not one enter/leave pair decode to nothing");

        // The lookup on a made-up map: four buckets, bucket 1 a chain of ids 9 and 5 ending at the sentinel, bucket 2 empty.
        struct Slot { const void* value; const Slot* next; };
        const std::uint32_t nine = 9, five = 5, two = 2;
        Slot sentinel{nullptr, nullptr}, second{&five, &sentinel};
        Slot slots[4]{{&two, nullptr}, {&nine, &second}, {&two, nullptr}, {&two, nullptr}};
        alignas(16) std::byte shader[0x200]{};
        const ShaderMapTable map{0xC0, 0xA4, 0xB0};
        const Slot* entries = slots;
        const Slot* end = &sentinel;
        const std::uint32_t capacity = 4;
        std::memcpy(shader+0xC0, &entries, sizeof(entries));
        std::memcpy(shader+0xA4, &capacity, sizeof(capacity));
        std::memcpy(shader+0xB0, &end, sizeof(end));
        Check(FindShaderMapEntry(shader, map, 9) == &nine && FindShaderMapEntry(shader, map, 5) == &five,
            "the lookup finds a variant at the head and down its bucket's chain");
        Check(!FindShaderMapEntry(shader, map, 13) && !FindShaderMapEntry(shader, map, 2) && !FindShaderMapEntry(shader, map, 6),
            "a missing variant: its chain ends at the sentinel, or its bucket is empty");
        const Slot* none = nullptr;
        std::memcpy(shader+0xC0, &none, sizeof(none));
        Check(!FindShaderMapEntry(shader, map, 9), "a shader without a map has no variant");
    }
    {
        // Bytes of the sun accumulate query from Ghidra Combined: OG AccumulateSunShadowLight+0x31
        // (rva 28503b1) and AE 1.11.240 MainRenderSetup+0x195 (rva 21f3245).
        const std::uint8_t og[]={0xe8,0x9a,0xb4,0x47,0xff,0x84,0xc0,0x74,0x27,0x80,0x3d,0xcb,0x8f,0x07,0x01,0x00,0x74,0x1e,
            0x48,0x8b,0x0d,0xa6,0x17,0xed,0x03,0x48,0x8d,0x15,0xef,0x2f,0xed,0x03,0x48,0x8b,0x89,0x08,0x02,0x00,0x00};
        const std::uint8_t ae[]={0xe8,0xd6,0xb6,0x5e,0xff,0x84,0xc0,0x74,0x23,0x80,0x3d,0xef,0x48,0xda,0x00,0x00,0x74,0x1a,
            0x48,0x8b,0x0d,0x02,0xad,0xc6,0x01,0x48,0x8d,0x15,0xdb,0x49,0xda,0x00,0x48,0x8b,0x89,0x08,0x02,0x00,0x00};
        const auto o=DecodeSunAccumulateSite(og,0x28503b1),a=DecodeSunAccumulateSite(ae,0x21f3245);
        Check(o && o->shadows==0x38c938c && o->sceneNode==0x6721b70 && o->cullingGroup==0x67233c0,
            "OG sun accumulate site decodes bShadows, St and kCullingGroup");
        Check(a && a->shadows==0x2f97b44 && a->sceneNode==0x3e5df60 && a->cullingGroup==0x2f97c40,
            "AE sun accumulate site decodes bShadows, St and kCullingGroup");
        // Next-Gen 1.10.984 (rva 20960a5): AE's code at its own addresses.
        const std::uint8_t ng[]={0xe8,0x16,0xd6,0x62,0xff,0x84,0xc0,0x74,0x23,0x80,0x3d,0xef,0xfe,0xc8,0x00,0x00,0x74,0x1a,
            0x48,0x8b,0x0d,0xb2,0xc5,0xc0,0x01,0x48,0x8d,0x15,0xdb,0xff,0xc8,0x00,0x48,0x8b,0x89,0x08,0x02,0x00,0x00};
        const auto n=DecodeSunAccumulateSite(ng,0x20960a5);
        Check(n && n->shadows==0x2d25fa4 && n->sceneNode==0x3ca2670 && n->cullingGroup==0x2d260a0,
            "NG sun accumulate site decodes bShadows, St and kCullingGroup");
        // Anniversary 1.11.221 (rva 21eb815): 1.11.240's code at its own addresses.
        const std::uint8_t ae221[]={0xe8,0x46,0x2c,0x5f,0xff,0x84,0xc0,0x74,0x23,0x80,0x3d,0xcf,0x12,0xda,0x00,0x00,0x74,0x1a,
            0x48,0x8b,0x0d,0xf2,0xbd,0xc5,0x01,0x48,0x8d,0x15,0xbb,0x13,0xda,0x00,0x48,0x8b,0x89,0x08,0x02,0x00,0x00};
        const auto p=DecodeSunAccumulateSite(ae221,0x21eb815);
        Check(p && p->shadows==0x2f8caf4 && p->sceneNode==0x3e47620 && p->cullingGroup==0x2f8cbf0,
            "1.11.221 sun accumulate site decodes bShadows, St and kCullingGroup");
        // Anniversary 1.11.191 (rva 21eb735): the same code again at its own addresses.
        const std::uint8_t ae191[]={0xe8,0x06,0x2c,0x5f,0xff,0x84,0xc0,0x74,0x23,0x80,0x3d,0x6f,0x13,0xda,0x00,0x00,0x74,0x1a,
            0x48,0x8b,0x0d,0x52,0xbe,0xc5,0x01,0x48,0x8d,0x15,0x5b,0x14,0xda,0x00,0x48,0x8b,0x89,0x08,0x02,0x00,0x00};
        const auto q=DecodeSunAccumulateSite(ae191,0x21eb735);
        Check(q && q->shadows==0x2f8cab4 && q->sceneNode==0x3e475a0 && q->cullingGroup==0x2f8cbb0,
            "1.11.191 sun accumulate site decodes bShadows, St and kCullingGroup");
        std::uint8_t changed[sizeof(og)];std::memcpy(changed,og,sizeof(og));changed[0x20]=0x4c;
        Check(!DecodeSunAccumulateSite(changed,0x28503b1),"a different instruction rejects the site");
    }
    Rule r{true,1000,150,.035f,0};PreparedPointRule prepared(r);
    std::mt19937 generator(9332);
    std::uniform_real_distribution<float> position(-60000,60000), radius(.01f,300), unit(-1,1), reachRange(0,20000);
    for (int i=0;i<200000;++i) {
        Sphere s{{position(generator),position(generator),position(generator)},radius(generator)};
        Vec3 eye{position(generator),position(generator),position(generator)};
        Vec3 lamp{position(generator),position(generator),position(generator)};
        const float reach=i%4 ? reachRange(generator) : 0.0f;
        Check(!CullPointSquared(prepared,s,eye,lamp,reach)||CullPoint(r,s,eye,lamp,reach),"squared rule never removes a reference-kept caster");
    }
    // Lamps close to small casters exercise the clamp and the near-light boundary.
    std::uniform_real_distribution<float> nearOffset(-3000,3000), smallRadius(.01f,40);
    for (int i=0;i<200000;++i) {
        Sphere s{{position(generator),position(generator),position(generator)},smallRadius(generator)};
        Vec3 lamp{s.center.x+nearOffset(generator),s.center.y+nearOffset(generator),s.center.z+nearOffset(generator)};
        Vec3 eye{s.center.x+position(generator)/4,s.center.y+position(generator)/4,s.center.z};
        const float reach=reachRange(generator)/4;
        Check(!CullPointSquared(prepared,s,eye,lamp,reach)||CullPoint(r,s,eye,lamp,reach),"squared rule keeps every lamp-scaled reference decision");
    }
    for (float rad:{.1f,1.f,10.f,99.f}) {
        const float boundary=rad+std::max(r.minDistance,rad/r.minAngularSize);
        for (float d:{std::nextafter(boundary,0.f),boundary,std::nextafter(boundary,INFINITY)})
            Check(!CullPointSquared(prepared,{{d,0,0},rad},{},{-10000,0,0}),"ambiguous distance boundary retained");
        const float nearLamp=rad+std::max(1.0f,rad/kNearLightAngular);
        for (float d:{std::nextafter(nearLamp,0.f),nearLamp,std::nextafter(nearLamp,INFINITY)})
            Check(!CullPointSquared(prepared,{{10000,0,0},rad},{},{10000+d,0,0}),"near-lamp threshold retained");
    }
    const float nan=std::numeric_limits<float>::quiet_NaN(),inf=std::numeric_limits<float>::infinity();
    for (float f:{nan,inf,-inf,0.f,-1.f}) {
        Check(!CullPointSquared(prepared,{{10000,0,0},f},{},{20000,0,0}),"invalid radius retained");
        Check(!CullPointSquared(prepared,{{f,0,0},10},{nan,0,0},{20000,0,0}),"invalid coordinates retained");
    }
    r.enabled=false;Check(!CullPointSquared(PreparedPointRule(r),{{10000,0,0},10},{},{20000,0,0}),"disabled rule");
    const float matrix[4][4]={{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,1,0}};
    const auto view=WideReceiverFrustum(matrix);
    Check(view.valid,"perspective matrix accepted");
    Check(CullPointShadowVolume(view,{{1000,0,100},10},{0,0,100}),"entire shadow cone outside view");
    Check(!CullPointShadowVolume(view,{{1000,0,100},10},{1200,0,100}),"offscreen caster with shadow toward visible receivers retained");
    Check(!CullPointShadowVolume(view,{{0,0,100},10},{1000,0,100}),"visible caster retained");
    Check(!CullPointShadowVolume(view,{{1000,0,100},1000},{0,0,100}),"large intersecting precombine retained");
    Check(!CullPointShadowVolume(view,{{1000,0,100},10},{1001,0,100}),"lamp inside caster retained");
    float invalid[4][4]{};Check(!WideReceiverFrustum(invalid).valid,"zero matrix refused");
    invalid[0][0]=nan;Check(!WideReceiverFrustum(invalid).valid,"NaN matrix refused");
    Check(!CullPointShadowVolume({},{{1000,0,100},10},{0,0,100}),"unrecognized camera forwards");
    // Independent point samples along the actual sphere's infinite shadow rays.
    // A rejection certificate must never have a visible witness.
    for (int i=0;i<10000;++i) {
        Sphere s{{position(generator),position(generator),position(generator)},radius(generator)};
        Vec3 lamp{position(generator),position(generator),position(generator)};
        if (!CullPointShadowVolume(view,s,lamp)) continue;
        for (int sample=0;sample<32;++sample) {
            Vec3 d{unit(generator),unit(generator),unit(generator)};
            const float length=std::hypot(d.x,d.y,d.z);
            if (length<.0001f) continue;
            const Vec3 surface{s.center.x+s.radius*d.x/length,s.center.y+s.radius*d.y/length,s.center.z+s.radius*d.z/length};
            for (float t:{1.f,2.f,10.f,1000.f}) {
                Vec3 receiver{lamp.x+t*(surface.x-lamp.x),lamp.y+t*(surface.y-lamp.y),lamp.z+t*(surface.z-lamp.z)};
                Check(!Inside(view,receiver),"rejected cone has no visible sampled receiver");
            }
        }
    }
    DecisionCache cache;auto traversal=cache.Begin();
    DecisionKey key{0x12340,{{10000,0,0},10},{20000,0,0}};
    std::uint8_t result{};
    Check(!cache.Find(traversal,key,result),"fresh memo empty");
    cache.Put(traversal,key,2);Check(cache.Find(traversal,key,result)&&result==2,"exact memo hit");
    auto moved=key;moved.bound.center.x+=1;
    Check(!cache.Find(traversal,moved,result),"moving caster invalidates memo");
    moved=key;moved.light.x+=1;Check(!cache.Find(traversal,moved,result),"moving light invalidates memo");
    moved=key;moved.bound.radius+=1;Check(!cache.Find(traversal,moved,result),"changed radius invalidates memo");
    Check(!cache.Find(cache.Begin(),key,result),"new light/traversal cannot reuse old result");
    auto inner=cache.Begin();cache.Put(inner,key,0);
    Check(!cache.Find(traversal,key,result),"nested traversal collision cannot reuse inner decision");
    Check(cache.Find(inner,key,result)&&result==0,"kept decisions are memoized too");
    Check(!cache.Find(0,key,result),"missing traversal fails open");
    // Exercise the same transaction algorithm used by the native installer.
    FakePages success;
    Check(InstallTransaction(3,success).active,"complete transaction enables hooks");
    FakePages failedPrepare;failedPrepare.prepare=false;
    Check(!InstallTransaction(3,failedPrepare).active && failedPrepare.slots[0]==1,
        "prepare failure writes no pointers");
    FakePages failedRestore;failedRestore.restoreFailures=1;
    const auto rolledBack=InstallTransaction(3,failedRestore);
    Check(!rolledBack.active && rolledBack.rollbackComplete && rolledBack.protectionsRestored &&
        failedRestore.slots==std::array<int,3>{1,1,1},"restore failure rolls back every installed pointer");
    FakePages conflict;conflict.conflict=2;
    const auto collided=InstallTransaction(3,conflict);
    Check(!collided.active && collided.rollbackComplete && conflict.slots==std::array<int,3>{1,1,3},
        "CAS conflict rolls back our writes and preserves foreign pointer");
    FakePages changed;changed.conflict=2;changed.concurrentReplacement=true;
    Check(InstallTransaction(3,changed).rollbackComplete && changed.slots[0]==3,
        "concurrent replacement during rollback survives");
    FakePages failedRollback;failedRollback.restoreFailures=1;failedRollback.rollbackFailure=1;
    const auto residual=InstallTransaction(3,failedRollback);
    Check(!residual.active && !residual.rollbackComplete,"failed rollback never enables residual callbacks");
    FakePages persistent; persistent.restoreFailures=100;
    const auto protection=InstallTransaction(3,persistent);
    Check(!protection.active && protection.rollbackComplete && !protection.protectionsRestored,
        "persistent page failure is reported after pointer rollback");
    {
        // A partial set (2026-11-13: the sites another mod changed stay out of the transaction): the same all-or-nothing rules apply
        // to what remains, and an empty set (every needed site changed) is a transaction that writes nothing.
        FakePages none;
        const auto empty=InstallTransaction(0,none);
        Check(empty.active && none.slots==std::array<int,3>{1,1,1},"a transaction of no sites writes nothing and stands");
        FakePages two;
        Check(InstallTransaction(2,two).active && two.slots==std::array<int,3>{2,2,1},"a partial set writes only its sites");
        FakePages twoConflict;twoConflict.conflict=1;
        const auto partial=InstallTransaction(2,twoConflict);
        Check(!partial.active && partial.rollbackComplete && twoConflict.slots==std::array<int,3>{1,3,1},
              "a conflict in a partial set rolls back its writes and keeps the foreign pointer");
    }
    {
        // What stands down when another mod changed an engine function (StandDown, HookTransaction.h, 2026-11-13).
        InstallNeeds shipped{};  // 1.0.8's defaults: staggered cascades and the worker; lamp reuse's filter
        shipped.cadence=true;shipped.worker=true;shipped.lampFilter=true;
        const auto same=StandDown(shipped,ForeignSites{});
        Check(same.cadence && same.worker && same.lampFilter && !same.sunRules,"nothing changed: nothing stands down");
        Check(InstallSites(same,ForeignSites{})==std::array<bool,4>{true,false,false,true},"the sun's update and Render sites");
        ForeignSites update{};update.hooks[0]=true;
        const auto noUpdate=StandDown(shipped,update);
        Check(!noUpdate.cadence && noUpdate.worker && noUpdate.lampFilter,
              "a foreign sun update stands down the staggered cascades (their plan), not the worker or lamp reuse");
        Check(InstallSites(noUpdate,update)==std::array<bool,4>{false,false,false,true},"the worker still takes the sun's Render site");
        ForeignSites render{};render.hooks[3]=true;
        auto rules=shipped;rules.sunRules=true;
        const auto noRender=StandDown(rules,render);
        Check(!noRender.cadence && !noRender.worker && noRender.sunRules && noRender.lampFilter,
              "a foreign sun Render stands down the staggered cascades and the worker; the sun rules keep the update");
        Check(InstallSites(noRender,render)==std::array<bool,4>{true,false,false,false},"only the update site is hooked then");
        ForeignSites both{};both.hooks[0]=both.hooks[3]=true;
        auto glare=shipped;glare.glare=true;
        const auto fusion=StandDown(glare,both);
        Check(!fusion.cadence && !fusion.worker && fusion.lampFilter && fusion.glare,
              "both sun sites foreign (Fusion Shaders' detours at load): lamp reuse and the glare poll remain");
        Check(InstallSites(fusion,both)==std::array<bool,4>{false,false,false,false},"no vtable site is touched then");
        ForeignSites handler{};handler.shadowHandler=true;
        auto lamps=rules;lamps.spotRules=true;lamps.omniRules=true;
        const auto noHandler=StandDown(lamps,handler);
        Check(!noHandler.cadence && !noHandler.sunRules && !noHandler.spotRules && !noHandler.lampFilter && noHandler.worker &&
              noHandler.omniRules,"a foreign shadow-map handler stands down what its filters hand on to; the omni rules sit on the culler");
        ForeignSites camera{};camera.camera=true;
        auto viewer=lamps;viewer.vrRedraw=true;
        const auto noCamera=StandDown(viewer,camera);
        Check(!noCamera.omniRules && !noCamera.spotRules && !noCamera.vrRedraw && noCamera.cadence && noCamera.worker,
              "a foreign camera getter stands down the lamp rules and VR's redraw only");
        ForeignSites culler{};culler.hooks[2]=true;
        const auto noCuller=StandDown(lamps,culler);
        Check(!noCuller.omniRules && noCuller.spotRules && noCuller.cadence,"a foreign omni culler stands down the omni lamp rules only");
        ForeignSites occlusion{};occlusion.occlusionHandler=true;
        auto rain=shipped;rain.rainRule=true;
        Check(!StandDown(rain,occlusion).rainRule && StandDown(rain,occlusion).cadence,"a foreign rain handler stands down the rain rule only");
        InstallNeeds lampsOnly{};lampsOnly.lampFilter=true;
        Check(StandDown(lampsOnly,both).lampFilter && InstallSites(lampsOnly,both)==std::array<bool,4>{},
              "a foreign site nothing needs changes nothing");
        auto vr=shipped;vr.vr=true;vr.cadence=false;
        Check(NeededSites(vr)==std::array<bool,4>{false,false,false,false},"Fallout 4 VR takes neither sun site");
        auto nextToCbro=shipped;nextToCbro.cbro=true;
        Check(NeededSites(nextToCbro)==std::array<bool,4>{false,false,false,true},"next to CBRO the sun update site stays the engine's");
        Check(StandDown(nextToCbro,update).worker && StandDown(nextToCbro,update).cadence,
              "next to CBRO a foreign update site needs nothing standing down");
    }
    for (std::uint8_t decision:std::array<std::uint8_t,5>{kKeepCaster,kSmallCaster,kVolumeOnly,kFarActor,4}) {
        Check(!RemovePointDecision(decision,true),"dry run never removes");
        Check(RemovePointDecision(decision,false)==(decision==kSmallCaster || decision==kFarActor),
            "unvalidated volumes always forward");
    }
    struct CountingAtomic {
        std::uint64_t sum{},calls{};
        void fetch_add(std::uint64_t n,std::memory_order) { sum+=n;++calls; }
    } counter;
    FlushCounter(counter,0);Check(counter.calls==0,"empty traversal performs no atomic writes");
    FlushCounter(counter,123);Check(counter.calls==1 && counter.sum==123,"one flush accounts for entire traversal");
    {
        Check(ShardedCounters<3>::shardAlignment>=64,"each thread's counters own whole cache lines");
        ShardedCounters<3> sharded;
        std::vector<std::thread> threads;
        for (int t=0;t<8;++t) threads.emplace_back([&sharded,t] {
            for (int i=0;i<100000;++i) sharded.Add(0);
            sharded.Add(1,static_cast<std::uint64_t>(t));
            sharded.Add(2,0);
        });
        for (auto& thread:threads) thread.join();
        Check(sharded.Sample(0,false)==800000,"concurrent per-thread adds sum exactly");
        Check(sharded.Sample(1,false)==28 && sharded.Sample(2,false)==0,"counters stay separate");
        Check(sharded.Sample(0,true)==800000 && sharded.Sample(0,false)==0,"a reset reports the total and restarts at zero");
        sharded.Add(0,5);
        Check(sharded.Sample(0,false)==5 && sharded.Sample(1,false)==28,"counts after a reset; other counters unaffected");
        Check(sharded.Sample(3,true)==0,"an out-of-range counter reads zero");
        ShardedCounters<3> other;
        other.Add(0,7);
        Check(other.Sample(0,false)==7 && sharded.Sample(0,false)==5,"instances never share a thread's shard");
    }
    {
        CadenceSettings s;
        CascadeView view;
        view.count=3;view.eye={100,200,300};view.sun={0.3f,0.4f,0.866f};view.cell=7;
        view.rotation={1,0,0,0,1,0,0,0,1};view.slots={6ull<<32,6ull<<32|1,6ull<<32|2,0};
        view.frustum={-1,1,1,-1,5,10000};view.light=100;
        view.cameras={101,102,103,0};view.accumulators={201,202,203,0};
        CascadeCadence cadence;
        // A new cascade set renders everything once.
        Check(cadence.Plan(s,view)==0,"a new cascade set renders every cascade");
        cadence.Rendered(7,view);
        std::array<int,3> lastRender{1,1,1};
        for (int frame=2;frame<40;++frame) {
            const auto skip=cadence.Plan(s,view);
            Check(!(skip&1),"cascade 0 always renders");
            Check(std::popcount(skip)<=1,"at most one cascade waits per frame");
            for (int c=0;c<3;++c) if (!(skip>>c&1)) lastRender[c]=frame;
            for (int c=0;c<3;++c) Check(frame-lastRender[c]<2,"every cascade renders at least every other frame");
            if (frame>2) Check(skip==2 || skip==4,"middle and far take turns");
            cadence.Rendered(7&~skip,view);
        }
        // Smooth frame pacing turns the shipped schedule (2/4, two waiting) into the turn-taking one.
        CadenceSettings shipped;shipped.farInterval=4;shipped.maxWaiting=2;
        const auto smooth=SmoothPacing(shipped);
        Check(smooth.midInterval==2 && smooth.farInterval==2 && smooth.maxWaiting==1,"smooth pacing: 2/2, one waiting");
        CascadeCadence even,uneven;
        even.Plan(smooth,view);even.Rendered(7,view);uneven.Plan(shipped,view);uneven.Rendered(7,view);
        int evenSkips=0,unevenNone=0;
        for (int frame=2;frame<42;++frame) {
            const auto a=even.Plan(smooth,view),b=uneven.Plan(shipped,view);
            if (frame>2) { Check(std::popcount(a)==1,"smooth pacing: every frame skips exactly one cascade");++evenSkips; }
            if (frame>4 && b==6) ++unevenNone;
            even.Rendered(7&~a,view);uneven.Rendered(7&~b,view);
        }
        Check(evenSkips==39 && unevenNone==9,"the shipped schedule has a frame with neither cascade every fourth frame");
        CadenceSettings flat;flat.midInterval=1;flat.farInterval=4;flat.maxWaiting=2;
        Check(SmoothPacing(flat).farInterval==4 && SmoothPacing(flat).maxWaiting==1,"without a middle interval the far one stays");
        {
            // NearCascadeInterval=2 with 2 splits, FarCascadeInterval=2 and one waiting: near and far take turns.
            CadenceSettings two;two.nearInterval=2;two.farInterval=2;two.maxWaiting=1;
            CascadeView v=view;v.count=2;
            CascadeCadence c;
            Check(c.Plan(two,v)==0,"near interval: a new cascade set renders both");
            c.Rendered(3,v);
            std::uint32_t previous=0;
            for (int frame=2;frame<30;++frame) {
                const auto skip=c.Plan(two,v);
                Check(skip==1 || skip==2,"near interval: every frame draws exactly one of the two cascades");
                if (frame>2) Check(skip!=previous,"near interval: the near and far cascades strictly alternate");
                previous=skip;
                c.Rendered(3&~skip,v);
            }
            // A move past the limit still renders the near cascade at once.
            CascadeCadence m;m.Plan(two,v);m.Rendered(3,v);
            CascadeView moved=v;moved.eye.x+=65;
            Check(!(m.Plan(two,moved)&1),"near interval: a move past the limit renders the near cascade");
            // The CrunchyBiscuit007 setting turns the shipped schedule into exactly this one.
            const auto crunchy=CrunchyBiscuit007(shipped);
            Check(crunchy.nearInterval==2 && crunchy.farInterval==2 && crunchy.maxWaiting==1,"CrunchyBiscuit007 setting: near 2, far 2, one waiting");
            CascadeCadence b;b.Plan(crunchy,v);b.Rendered(3,v);
            std::uint32_t last=0;
            for (int frame=2;frame<20;++frame) {
                const auto skip=b.Plan(crunchy,v);
                Check((skip==1 || skip==2) && (frame==2 || skip!=last),"CrunchyBiscuit007 setting: near and far take turns");
                last=skip;b.Rendered(3&~skip,v);
            }
            // The default keeps the near cascade on every frame, as before.
            CascadeCadence d;CadenceSettings shippedTwo;shippedTwo.farInterval=2;shippedTwo.maxWaiting=1;
            d.Plan(shippedTwo,v);d.Rendered(3,v);
            for (int frame=2;frame<12;++frame) {
                const auto skip=d.Plan(shippedTwo,v);
                Check(!(skip&1),"the default near interval never keeps the near cascade");
                d.Rendered(3&~skip,v);
            }
        }
        const auto guarded=[&](auto change,const char* why) {
            CascadeCadence c;CascadeView v=view;
            c.Plan(s,v);c.Rendered(7,v);
            change(v);
            Check(c.Plan(s,v)==0,why);
        };
        guarded([](CascadeView& v){ v.eye.x+=65; },"a move past the limit renders all");
        {
            // The slow-sun clock (2026-11-03): slide length from the blend progress and the frame time.
            const auto slide=[](float seconds,float frameMs,int frames) {
                SunSlideClock clock;
                float t=0;
                for(int i=0;i<frames && t<1.0f;++i){ clock.Observe(t,frameMs); t+=frameMs/1000.0f/seconds; }
                return clock;
            };
            const auto slow=slide(10,16.7f,300);
            Check(slow.Slow(3) && std::fabs(slow.seconds-10)<0.1f,"a 10-second slide at 60 fps measures about 10 s");
            const auto vanilla=slide(1,16.7f,300);
            Check(!vanilla.Slow(3) && std::fabs(vanilla.seconds-1)<0.05f,"vanilla's 1-second slide never engages");
            Check(!slide(10,16.7f,1).Slow(3),"one frame is no measurement");
            SunSlideClock idle;
            for(int i=0;i<100;++i) idle.Observe(1.0f,16.7f);
            Check(idle.seconds==0,"no slide (t = 1) gives no sample");
            SunSlideClock restart=slow;
            restart.Observe(0.9f,16.7f);restart.Observe(0.0f,16.7f);
            Check(std::fabs(restart.seconds-slow.seconds)<0.5f,"a new slide (t drops to 0) gives no sample");
            SunSlideClock stalled=slow;
            stalled.Observe(stalled.lastProgress,16.7f);stalled.Observe(stalled.lastProgress+0.01f,0.0f);
            Check(stalled.seconds==slow.seconds,"a frame without progress or frame time gives no sample");
        }
        {
            // The smoothed-sun detector (2026-11-13): the sun's shadow target turned by a tiny angle on most frames.
            const auto turned=[](float degrees) {
                const double a=0.6+degrees*0.017453292519943295;  // a turn about the z axis from 0.6 rad
                return Vec3{static_cast<float>(std::cos(a)*0.8),static_cast<float>(std::sin(a)*0.8),0.6f};
            };
            constexpr std::uintptr_t light=0x1000;
            // A game sun: the target stays exactly where it is, then steps by fSunUpdateThreshold (0.5 degrees).
            SmoothSunDetector game;
            float at=0;
            bool ever=false;
            for (int frame=0;frame<2000;++frame) {
                if (frame%300==299) at+=0.5f;
                ever|=game.Observe(turned(at),light) || game.Engaged();
            }
            Check(!ever && game.Turns()==0,"a game sun that steps and stands still never engages");
            // Fusion Shaders' Smooth Sun Shadows: a new direction every frame, a hundredth of a degree or less apart.
            SmoothSunDetector smooth;
            at=0;
            int engagedAt=-1;
            for (int frame=0;frame<200;++frame) {
                at+=0.002f;
                if (smooth.Observe(turned(at),light)) engagedAt=frame;
            }
            Check(smooth.Engaged() && engagedAt>=static_cast<int>(SmoothSunDetector::window) && engagedAt<=static_cast<int>(SmoothSunDetector::window)+1,
                  "a sun turning a little every frame engages once the window is full");
            Check(!SmoothSunDetector{}.Observe(turned(0),light),"one frame is no verdict");
            // Below the float's grain a frame may repeat: still most frames turn.
            SmoothSunDetector grainy;
            at=0;
            for (int frame=0;frame<200;++frame) { if (frame%5) at+=0.001f; grainy.Observe(turned(at),light); }
            Check(grainy.Engaged(),"four tiny turns in five frames still engage");
            // A smoothed direction held for 4 frames (as Fusion would beside Faster Shadows' far interval): turns on 1 frame in 4,
            // 16 of 64. Above about 80 fps the far cascade's 50 ms age outlasts 4 frames, so it engages too.
            SmoothSunDetector held;
            at=0;
            for (int frame=0;frame<400;++frame) { if (frame%4==0) at+=0.008f; held.Observe(turned(at),light); }
            Check(held.Engaged() && held.Turns()==16,"a direction held for 4 frames engages (16 tiny turns of 64)");
            // Held for 8 frames: 8 of 64, under the threshold of 12.
            SmoothSunDetector sparse;
            at=0;
            for (int frame=0;frame<400;++frame) { if (frame%8==0) at+=0.016f; sparse.Observe(turned(at),light); }
            Check(!sparse.Engaged() && sparse.Turns()==8,"a direction held for 8 frames does not engage (8 tiny turns of 64)");
            auto heldStops=held;
            for (std::uint32_t frame=0;frame<SmoothSunDetector::window;++frame) heldStops.Observe(turned(at),light);
            Check(!heldStops.Engaged(),"a held smoothed sun lets go once the target stands still");
            // Turns past the limit every frame (a time skip, a very fast sun): not a smoothed sun.
            SmoothSunDetector fast;
            at=0;
            for (int frame=0;frame<200;++frame) { at+=0.08f; fast.Observe(turned(at),light); }
            Check(!fast.Engaged() && fast.Turns()==0,"turns past 0.05 degrees are steps, not tiny turns");
            // It lets go once the sun stops turning a little (the smoothing switched off), and another light starts over.
            auto stops=smooth;
            for (std::uint32_t frame=0;frame<SmoothSunDetector::window;++frame) stops.Observe(turned(at),light);
            Check(!stops.Engaged(),"a target that stands still again lets go");
            auto other=smooth;
            other.Observe(turned(at+0.002f),light+0x10);
            Check(!other.Engaged() && other.Turns()==0,"another light starts over");
            auto broken=smooth;
            broken.Observe(Vec3{std::numeric_limits<float>::quiet_NaN(),0,1},light);
            Check(!broken.Engaged() && broken.Turns()==0,"an unreadable target starts over");
            Check(smoothSunTurnDegrees==0.05f,"the tolerance it engages is Sun Shadow Sync Fix's 0.05 degrees");
        }
        {
            // Leftover passes (ShadowPassesQueued, 2026-11-13): an accumulator laid out as every desktop runtime's.
            std::vector<std::byte> accumulator(0x500,std::byte{0}),renderer(0x400,std::byte{0}),group(0x40,std::byte{0});
            const auto put32=[](std::vector<std::byte>& at,std::size_t offset,std::uint32_t value) { std::memcpy(at.data()+offset,&value,4); };
            for (std::size_t list=0;list<13;++list) {
                put32(accumulator,0xC8+0x2E0+list*8,0xFFFF);put32(accumulator,0xC8+0x2E4+list*8,0xFFFF);
                put32(renderer,0x2E0+list*8,0xFFFF);put32(renderer,0x2E4+list*8,0xFFFF);
            }
            accumulator[0x418]=std::byte{1};  // auto-clear
            const auto* base=accumulator.data();
            Check(!ShadowPassesQueued(base) && !ShadowPassesQueued(nullptr),"an accumulator drawn and emptied holds nothing");
            put32(accumulator,0x3B0,7);
            Check(ShadowPassesQueued(base),"a pass group in its BSUtilityShader list (+0x3B0) is queued");
            accumulator[0x418]=std::byte{0};
            Check(!ShadowPassesQueued(base),"without auto-clear the passes stay for every draw by design: not left over");
            accumulator[0x418]=std::byte{1};
            put32(accumulator,0x3B0,0xFFFF);put32(accumulator,0xC8+0x2E0,3);
            Check(!ShadowPassesQueued(base),"another shader type's list is not drawn by a shadow map");
            put32(accumulator,0xC8+0x2E0,0xFFFF);
            const std::byte* groupAt=group.data();
            std::memcpy(accumulator.data()+0x420+9*8,&groupAt,sizeof(groupAt));
            const std::byte* rendererAt=renderer.data();
            std::memcpy(group.data(),&rendererAt,sizeof(rendererAt));
            renderer[0x350]=std::byte{1};
            Check(!ShadowPassesQueued(base),"an empty geometry group 9 holds nothing");
            put32(renderer,0x2E0+12*8,0);
            Check(ShadowPassesQueued(base),"a pass in any list of geometry group 9 is queued");
            group[0x20]=std::byte{1};
            Check(!ShadowPassesQueued(base),"a persistent group's list is drawn every time by design");
            group[0x20]=std::byte{0};renderer[0x350]=std::byte{0};
            Check(!ShadowPassesQueued(base),"nor is a group whose renderer keeps its passes");
        }
        {
            // Age limits (CascadeAge, 2026-11-02): at high frame rates a kept cascade waits as long in time as at 60 fps.
            Check(AgedInterval(4,50,16.7f,32)==4 && AgedInterval(2,25,16.7f,32)==2,"at 60 fps the frame intervals stand");
            Check(AgedInterval(4,50,4,32)==12 && AgedInterval(2,25,4,32)==6,"at 250 fps the far cascade waits 12 frames, the middle 6");
            Check(AgedInterval(4,50,1,32)==32,"at most the cap");
            Check(AgedInterval(4,0,4,32)==4 && AgedInterval(4,50,0,32)==4,"no limit, or no frame time yet: the frame interval");
            Check(AgedInterval(1,50,4,32)==1,"a cascade drawn every frame stays so");
            const auto farRenders=[&](float frameMs) {
                CadenceSettings aged=s;aged.midInterval=2;aged.farInterval=4;aged.maxWaiting=2;aged.midMaxAgeMs=25;aged.farMaxAgeMs=50;
                CascadeCadence c;CascadeView v=view;v.frameMs=frameMs;
                c.Plan(aged,v);c.Rendered(7,v);
                int renders=0;
                for (int frame=0;frame<48;++frame) {
                    const auto skip=c.Plan(aged,v);
                    const auto drawn=7u&~skip;
                    if (drawn>>2&1) ++renders;
                    c.Rendered(drawn,v);
                }
                return renders;
            };
            Check(farRenders(4)<=5 && farRenders(4)>=3,"at 250 fps the far cascade draws about every 12 frames");
            Check(farRenders(0)>=8,"without a frame time it draws about every 4 or 5");
            CadenceSettings aged=s;aged.farInterval=4;aged.farMaxAgeMs=50;
            CascadeCadence c;CascadeView v=view;v.frameMs=4;c.Plan(aged,v);c.Rendered(7,v);c.Plan(aged,v);
            CascadeView moved=v;moved.eye.x+=65;
            Check(!(c.Plan(aged,moved)>>2&1),"a move still redraws an aged cascade at once");
        }
        {
            // A world transform compared by value: its rotation rows' unused fourth lanes may differ (2026-11-02).
            std::array<float,16> a{1,0,0,7, 0,1,0,7, 0,0,1,7, 10,20,30,1}, b=a;
            b[3]=-3;b[7]=99;b[11]=0.5f;
            Check(!TransformChanged(reinterpret_cast<const std::byte*>(a.data()),reinterpret_cast<const std::byte*>(b.data())),
                "different unused lanes are the same transform");
            b=a;b[13]=20.5f;
            Check(TransformChanged(reinterpret_cast<const std::byte*>(a.data()),reinterpret_cast<const std::byte*>(b.data())),"a moved translation differs");
            b=a;b[13]=20.016f;b[4]=-0.0f;b[2]=0.0007f;
            Check(!TransformChanged(reinterpret_cast<const std::byte*>(a.data()),reinterpret_cast<const std::byte*>(b.data())),
                "a settling item's jitter and a -0 are no move");
            b=a;b[1]=0.01f;
            Check(TransformChanged(reinterpret_cast<const std::byte*>(a.data()),reinterpret_cast<const std::byte*>(b.data())),"a turned rotation differs");
            b=a;b[15]=1.5f;
            Check(TransformChanged(reinterpret_cast<const std::byte*>(a.data()),reinterpret_cast<const std::byte*>(b.data())),"a new scale differs");
        }
        {
            // A shadow distance raised at run time (Shadow Boost) moves the last cascade's end out: its kept map would leave
            // the new band without shadows. A small or inward change keeps it (audit 2026-11-02).
            Check(SplitEndGrew(3000,3100) && !SplitEndGrew(3000,3050) && !SplitEndGrew(3000,2000),
                "only an end that moved out beyond the margin refuses");
            Check(!SplitEndGrew(0,5000) && !SplitEndGrew(3000,std::numeric_limits<float>::quiet_NaN()),"an unknown end never refuses");
            CascadeCadence c;CascadeView v=view;v.splitEnds={800,3000,10000,0};
            c.Plan(s,v);c.Rendered(7,v);
            CascadeView same=v;same.splitEnds[2]=10100;
            Check(c.Plan(s,same)!=0,"a far end that barely moved keeps the waiting cascade");
            CascadeCadence d;d.Plan(s,v);d.Rendered(7,v);
            CascadeView boosted=v;boosted.splitEnds[2]=20000;
            const auto skip=d.Plan(s,boosted);
            Check(!(skip>>2&1) && d.TakeRefusals()[static_cast<std::size_t>(CadenceRefusal::View)]==1,
                "the far cascade whose end moved out draws, counted as a view change");
        }
        {
            // The refusals say why a cascade that could have waited rendered (the Diagnostics log).
            const auto why=[&](auto change) {
                CascadeCadence c;CascadeView v=view;
                c.Plan(s,v);c.Rendered(7,v);
                change(v);c.Plan(s,v);
                return c.TakeRefusals();
            };
            const auto at=[](CadenceRefusal r){ return static_cast<std::size_t>(r); };
            Check(why([](CascadeView& v){ v.eye.x+=65; })[at(CadenceRefusal::Move)]==2,"a move is counted for both waiting cascades");
            Check(why([](CascadeView& v){ v.sun.x+=0.001f; })[at(CadenceRefusal::Sun)]==2,"a sun change is counted");
            Check(why([](CascadeView& v){ v.slots[1]^=1; })[at(CadenceRefusal::Slot)]==1,"a changed slot is counted for its cascade");
            Check(why([](CascadeView& v){ v.rotation={0.99863f,-0.05234f,0,0.05234f,0.99863f,0,0,0,1}; })[at(CadenceRefusal::Turn)]==2,
                "a turn is counted");
            CascadeCadence c;CascadeView v=view;c.Plan(s,v);c.Rendered(7,v);c.Plan(s,v);
            const auto none=c.TakeRefusals();
            Check(std::all_of(none.begin(),none.end(),[](std::uint32_t n){ return n==0; }) && c.TakeRefusals()[0]==0,
                "nothing is counted when the cascades may wait, and taking resets");
        }
        guarded([](CascadeView& v){ v.rotation={0.99863f,-0.05234f,0,0.05234f,0.99863f,0,0,0,1}; },"a 3 degree turn renders all");
        guarded([](CascadeView& v){ v.sun.x+=0.001f; },"a sun change renders all");
        guarded([](CascadeView& v){ v.sunPrevious.x+=0.001f; },"a previous sun direction change renders all");
        for (float phase : {-0.1f, 1.1f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
            guarded([phase](CascadeView& v){ v.sunBlendProgress=phase; },"invalid sun blend progress renders all");
        guarded([](CascadeView& v){ v.sunPrevious.x=std::numeric_limits<float>::quiet_NaN(); },"a non-finite previous sun renders all");
        {
            CascadeCadence c;CascadeView v=view;
            v.sunPrevious={0.31f,0.39f,0.866f};v.sunBlendProgress=0;
            c.Plan(s,v);c.Rendered(7,v);
            // Fallout changes the target once, then advances the camera blend
            // while that target stays constant. Target-only history misses it.
            for (int frame=1;frame<=20;++frame) {
                v.sunBlendProgress=static_cast<float>(frame)/20;
                Check(c.Plan(s,v)==0,"an advancing native sun blend refreshes all cascades despite a fixed target");
                c.Rendered(7,v);
            }
            v.sunPrevious=v.sun;
            Check(c.Plan(s,v)==0,"completing native sun history refreshes all cascades");
            c.Rendered(7,v);
            Check(c.Plan(s,v)!=0,"cascade reuse resumes when the native sun blend settles");
        }
        {
            // CadenceMaxSunTurn: a slow native sun blend no longer refreshes every cascade, a bigger
            // turn still does, and the default (cosine 1) keeps the exact comparison above.
            CadenceSettings tolerant=s;tolerant.minSunCosine=std::cos(0.25f*0.0174532925f);
            CascadeCadence c;CascadeView v=view;
            v.sunPrevious={0.31f,0.39f,0.866f};v.sunBlendProgress=0;
            c.Plan(tolerant,v);c.Rendered(7,v);
            int waited=0;
            for (int frame=1;frame<=20;++frame) {
                v.sunBlendProgress=static_cast<float>(frame)/20;
                const auto skip=c.Plan(tolerant,v);
                waited+=skip!=0;
                c.Rendered(7&~skip,v);
            }
            Check(waited>=15,"within the sun-turn limit a native sun blend lets cascades keep waiting");
            CascadeView turned=v;turned.sun={0.29297f,0.40517f,0.866f};  // the settled sun turned 1 degree
            Check(c.Plan(tolerant,turned)==0,"a sun turn past the limit refreshes every cascade");
            CascadeView broken=v;broken.sun={0,0,0};broken.sunBlendProgress=1;
            Check(c.Plan(tolerant,broken)==0,"an unusable sun direction refreshes every cascade");
        }
        {
            CascadeCadence c;CascadeView v=view;
            v.sunPrevious={0.31f,0.39f,0.866f};v.sunBlendProgress=0.5f;
            c.Plan(s,v);c.Rendered(7,v);
            Check(c.Plan(s,v)!=0,"an unchanged blend pose can reuse a map when time is paused");
        }
        guarded([](CascadeView& v){ v.cell=8; },"a cell change renders all");
        for (std::size_t plane=0;plane<view.frustum.size();++plane)
            guarded([plane](CascadeView& v){ v.frustum[plane]*=1.5f; },"a viewer projection change refreshes every cascade");
        guarded([](CascadeView& v){ v.orthographic=true; },"switching projection type refreshes all cascades");
        guarded([](CascadeView& v){ v.frustum[0]=std::numeric_limits<float>::quiet_NaN(); },"invalid projection never reuses a map");
        guarded([](CascadeView& v){ ++v.light; },"a new sun light cannot reuse the previous light's maps");
        {
            CascadeCadence c;CascadeView v=view;
            c.Plan(s,v);c.Rendered(7,v);
            ++v.cameras[2];
            Check(!(c.Plan(s,v)&4),"replacing a cascade camera invalidates its map");
            c.Rendered(7,v);
            ++v.accumulators[1];
            Check(!(c.Plan(s,v)&2),"replacing a cascade accumulator invalidates its map");
        }
        {
            struct SavedCamera { bool valid{true}; };
            std::array<SavedCamera,4> cameras;
            CascadeCadence c;c.Plan(s,view);c.Rendered(7,view);
            Check(c.Plan(s,view)!=0,"unchanged scene is reusable before load invalidation");
            ResetCascadeHistory(c,cameras);
            Check(std::none_of(cameras.begin(),cameras.end(),[](const auto& camera){return camera.valid;}),
                "load invalidates every saved cascade camera");
            Check(c.Plan(s,view)==0,"load at exactly the same pose, time and slots still refreshes every cascade");
            c.Rendered(7,view);
            Check(c.Plan(s,view)!=0,"reuse resumes after a post-load full render");
        }
        {
            CascadeCadence c;CascadeView v=view;
            c.Plan(s,v);c.Rendered(7,v);
            v.slots[2]^=1;
            Check(!(c.Plan(s,v)&4),"a different slice renders that cascade");
        }
        guarded([](CascadeView& v){ v.count=2; },"a different cascade count renders all");
        guarded([](CascadeView& v){ v.eye.x=std::numeric_limits<float>::quiet_NaN(); },"a non-finite eye renders all");
        {
            CascadeCadence c;CascadeView v=view;
            c.Plan(s,v);c.Rendered(7,v);
            v.eye.x+=60;v.rotation={0.99985f,-0.01745f,0,0.01745f,0.99985f,0,0,0,1};
            Check(c.Plan(s,v)!=0,"a small move and a 1 degree turn may still wait");
        }
        {
            CascadeCadence c;CascadeView v=view;
            c.Plan(s,v);c.Rendered(7,v);
            c.Plan(s,v);  // a frame planned but never rendered
            Check(c.Plan(s,v)==0,"after the interval without a render, everything renders");
        }
        {
            CadenceSettings every;every.midInterval=1;every.farInterval=1;
            CascadeCadence c;c.Plan(every,view);c.Rendered(7,view);
            for (int frame=0;frame<5;++frame) { Check(c.Plan(every,view)==0,"interval 1 never waits");c.Rendered(7,view); }
        }
        {
            CadenceSettings far3;far3.midInterval=1;far3.farInterval=3;
            CascadeCadence c;c.Plan(far3,view);c.Rendered(7,view);
            int farRenders=0;
            for (int frame=0;frame<30;++frame) {
                const auto skip=c.Plan(far3,view);
                Check(!(skip&3),"only the far cascade waits");
                farRenders+=!(skip&4);
                c.Rendered(7&~skip,view);
            }
            Check(farRenders==10,"interval 3 renders the far cascade every third frame");
        }
        {
            CadenceSettings two;two.maxWaiting=2;two.farInterval=4;
            CascadeCadence c;c.Plan(two,view);c.Rendered(7,view);
            std::array<int,3> last{1,1,1};
            int waits=0;
            for (int frame=2;frame<60;++frame) {
                const auto skip=c.Plan(two,view);
                Check(!(skip&1),"cascade 0 always renders with two waiting");
                Check(std::popcount(~skip&6u)<=1,"middle and far never render on the same frame");
                for (int k=0;k<3;++k) if (!(skip>>k&1)) last[k]=frame;
                Check(frame-last[1]<2 && frame-last[2]<=4,"the middle renders every other frame, the far waits at most one extra frame");
                Check(frame<8 || frame-last[2]<4,"once out of step with the middle, the far renders every fourth frame");
                if (frame>=20) waits+=std::popcount(skip);
                c.Rendered(7&~skip,view);
            }
            Check(waits==50,"in steady state 5 of every 8 cascade updates wait");
            CascadeView moved=view;moved.eye.x+=65;
            Check(c.Plan(two,moved)==0,"a move past the limit renders all with two waiting");
        }
        {
            CadenceSettings two;two.maxWaiting=2;
            CascadeCadence c;c.Plan(two,view);c.Rendered(7,view);
            Check(c.Plan(two,view)==6,"two waiting at equal intervals lets both wait once");
            c.Rendered(1,view);
            Check(c.Plan(two,view)==4,"cascades due together render one at a time, nearest first");
            c.Rendered(3,view);
            Check(c.Plan(two,view)==2,"the deferred cascade renders the next frame");
        }
        {
            CascadeCadence c;CascadeView one=view;one.count=1;
            c.Plan(s,one);c.Rendered(1,one);
            Check(c.Plan(s,one)==0,"a single cascade never waits");
        }
    }
    {
        // Staggered (FO4CS) rules. The view looks along +x from the origin; the sun shines straight
        // down, so a cascade's box spans world y (box x) and world x (box y).
        CadenceSettings s;s.policy=1;
        CascadeView base;
        base.count=3;base.eye={0,0,0};base.cell=7;base.light=100;
        base.cameras={101,102,103,0};base.accumulators={201,202,203,0};base.slots={6ull<<32,6ull<<32|1,6ull<<32|2,0};
        StaggeredView view;
        view.eye=base.eye;view.axes={Vec3{1,0,0},Vec3{0,0,1},Vec3{0,1,0}};
        view.halfWidth=1;view.halfHeight=0.6f;view.nearPlane=5;view.splitEnds={1000,3000,8000,0};view.blend=100;
        const Vec3 down{0,0,-1};
        view.fitForward={down,down,down,down};
        // A box around cascade `i`'s receiver slice with `margin` units to spare on every side.
        const auto fit=[&](const StaggeredView& v,std::uint32_t i,float margin) {
            const float nearDepth=i==0?v.nearPlane:std::max(v.nearPlane,v.splitEnds[i-1]-v.blend);
            const float farDepth=v.splitEnds[i]+v.blend;
            const float wide=farDepth*v.halfWidth+margin;
            return MakeKeptBox({v.eye.x,v.eye.y,10000},{down,Vec3{1,0,0},Vec3{0,1,0}},
                {v.eye.y-wide,v.eye.y+wide,v.eye.x+farDepth+margin,v.eye.x+nearDepth-margin,0,20000},2048,2048);
        };
        const auto boxes=[&](const StaggeredView& v,float margin) {
            std::array<KeptBox,4> b{};
            for (std::uint32_t i=0;i<3;++i) b[i]=fit(v,i,margin);
            return b;
        };
        Check(KeptBoxCovers(fit(view,1,50),view,1),"a box fitted around the slice covers it");
        Check(!KeptBoxCovers(fit(view,1,50),view,2),"a nearer cascade's box does not cover a farther slice");
        StaggeredView narrow=view;narrow.blend=150;
        Check(!KeptBoxCovers(fit(view,1,40),narrow,1),"a wider blend needs a larger box");
        Check(!KeptBoxCovers(KeptBox{},view,1),"an empty box covers nothing");
        Check(!MakeKeptBox({},{down,Vec3{1,0,0},Vec3{0,1,0}},{1,-1,1,-1,0,1},2048,2048).valid,"an inverted box is refused");
        Check(!MakeKeptBox({},{down,Vec3{1,0,0},Vec3{0,1,0}},{-1,1,1,-1,0,1},0,2048).valid,"a box without texels is refused");
        {
            StaggeredCadence c;
            Check(c.Plan(s,base,view)==0,"a new cascade set draws every cascade");
            c.Rendered(7,base,boxes(view,50));
            int waits=0;
            for (int frame=2;frame<42;++frame) {
                const auto skip=c.Plan(s,base,view);
                Check(!(skip&1),"the nearest cascade always draws");
                Check(std::popcount(skip)==1,"at 1/2/2 exactly one of middle and far waits every frame");
                waits+=std::popcount(skip);
                c.Rendered(7&~skip,base,boxes(view,50));
            }
            Check(waits==40,"middle and far take turns");
        }
        {
            CadenceSettings perf=s;perf.farInterval=4;
            StaggeredCadence c;c.Plan(perf,base,view);c.Rendered(7,base,boxes(view,50));
            std::array<int,3> last{1,1,1};int waits=0,both=0;
            for (int frame=2;frame<42;++frame) {
                const auto skip=c.Plan(perf,base,view);
                for (int k=0;k<3;++k) if (!(skip>>k&1)) last[k]=frame;
                Check(frame-last[1]<2 && frame-last[2]<4,"at 1/2/4 the middle draws every other frame, the far every fourth");
                Check(std::popcount(~skip&6u)<=1,"middle and far never draw on the same frame");
                waits+=std::popcount(skip);both+=skip==6;
                c.Rendered(7&~skip,base,boxes(view,50));
            }
            Check(waits==50 && both==10,"in steady state 5 of every 8 cascade updates wait, both on every fourth frame");
        }
        const auto settled=[&](StaggeredCadence& c) {
            c.Plan(s,base,view);c.Rendered(7,base,boxes(view,50));
            const auto skip=c.Plan(s,base,view);c.Rendered(7&~skip,base,boxes(view,50));
            return skip;
        };
        const auto after=[&](auto change,const char* why) {
            StaggeredCadence c;settled(c);
            CascadeView b=base;StaggeredView v=view;
            change(b,v);
            Check(c.Plan(s,b,v)==0,why);
        };
        after([](CascadeView& b,StaggeredView& v){ b.eye.x+=257;v.eye=b.eye; },"a camera jump draws every cascade");
        after([](CascadeView& b,StaggeredView&){ b.cell=8; },"a cell change draws every cascade");
        after([](CascadeView& b,StaggeredView&){ ++b.light; },"another light draws every cascade");
        after([](CascadeView& b,StaggeredView&){ b.eye.x=std::numeric_limits<float>::quiet_NaN(); },"a non-finite eye draws every cascade");
        after([](CascadeView&,StaggeredView& v){ v.fitForward[2]={0.0076f,0,-1}; },"a sun turn over 0.25 degrees draws every cascade");
        after([](CascadeView&,StaggeredView& v){ v.fitForward[2]={0,0,0}; },"a degenerate fitted camera draws every cascade");
        after([](CascadeView& b,StaggeredView&){ b.count=2; },"a different cascade count draws every cascade");
        {
            StaggeredCadence c;settled(c);
            StaggeredView v=view;v.fitForward[2]={0.0035f,0,-1};
            Check(c.Plan(s,base,v)!=0,"a sun turn of 0.2 degrees may still wait");
        }
        {
            StaggeredCadence c;settled(c);
            CascadeView b=base;StaggeredView v=view;
            b.eye.x+=200;v.eye=b.eye;  // under a jump, but the slice now ends past the kept boxes
            Check(c.Plan(s,b,v)==0,"receivers outside their kept box draw that cascade");
        }
        {
            StaggeredCadence c;
            c.Plan(s,base,view);c.Rendered(7,base,boxes(view,600));
            CascadeView b=base;StaggeredView v=view;
            b.eye.x+=200;v.eye=b.eye;
            Check(c.Plan(s,b,v)!=0,"a move the kept boxes still cover may wait");
        }
        {
            StaggeredCadence c;settled(c);
            CascadeView b=base;++b.cameras[1];++b.cameras[2];
            Check(c.Plan(s,b,view)==0,"a replaced cascade camera draws that cascade");
            c.Rendered(7,b,boxes(view,50));
            b.slots[2]^=1;b.slots[1]^=1;
            Check(c.Plan(s,b,view)==0,"a different slice draws that cascade");
        }
        {
            StaggeredCadence c;settled(c);
            c.Plan(s,base,view);  // planned but never rendered
            Check(c.Plan(s,base,view)==0,"a cascade past its interval without a draw is due");
        }
        {
            StaggeredCadence c;StaggeredView v=view;v.blend=std::numeric_limits<float>::quiet_NaN();
            c.Plan(s,base,v);c.Rendered(7,base,boxes(view,50));
            for (int frame=0;frame<4;++frame) Check(c.Plan(s,base,v)==0,"without the blend setting nothing waits");
        }
        {
            StaggeredCadence c;settled(c);
            c.Reset();
            Check(c.Plan(s,base,view)==0,"after a reset every cascade draws");
        }
        {
            // HoldFitFrames: rendered cascades keep their fitted box for N frames while it covers the view.
            CadenceSettings exact;  // minSunCosine 1: any sun change refits
            FitHold hold;
            Check(hold.Plan(3,exact,base,view,0)==0,"nothing is held before a first render");
            hold.Rendered(7,0,base,boxes(view,50));
            for (int frame=0;frame<3;++frame) Check(hold.Plan(3,exact,base,view,0)==7,"a covering box is held for N frames");
            Check(hold.Plan(3,exact,base,view,0)==0,"after N frames every cascade refits");
            hold.Rendered(7,0,base,boxes(view,50));
            Check(hold.Plan(3,exact,base,view,4)==3,"a cascade the cadence keeps is not held");
            FitHold moved;moved.Rendered(7,0,base,boxes(view,50));
            CascadeView b=base;StaggeredView v=view;b.eye.x+=200;v.eye=b.eye;
            Check(moved.Plan(3,exact,b,v,0)==0,"a view that leaves the held boxes refits");
            FitHold sun;sun.Rendered(7,0,base,boxes(view,50));
            CascadeView turned=base;turned.sun.x+=0.001f;
            Check(sun.Plan(3,exact,turned,view,0)==0,"a sun change refits in exact mode");
            FitHold replaced;replaced.Rendered(7,0,base,boxes(view,50));
            CascadeView other=base;++other.cameras[1];
            Check(replaced.Plan(3,exact,other,view,0)==5,"a replaced cascade camera refits that cascade");
            FitHold kept;kept.Rendered(7,0,base,boxes(view,50));
            kept.Plan(3,exact,base,view,0);kept.Rendered(7,7,base,boxes(view,600));
            Check(kept.Plan(3,exact,b,v,0)==0,"a held render does not replace the held box");
        }
    }
    {
        // SkipEmptyCascades: which depth ranges are empty (ends as UpdateCamerasI writes them).
        Check(EmptyCascades({800,3000,20000,0},3)==0,"Ultra and High keep every cascade");
        Check(EmptyCascades({800,3000,3000,0},3)==4,"3 splits at a 3000 shadow distance: the last cascade is empty");
        Check(EmptyCascades({800,3000,2000,0},3)==4,"a shadow distance below 3000 empties the last cascade too");
        Check(EmptyCascades({800,3000,1,14000},4)==4,"4 splits: the engine's 1.0 middle end is empty, the far one is not");
        Check(EmptyCascades({800,700,0,0},2)==2,"2 splits below 800 empty the second cascade");
        Check(EmptyCascades({800,3000,0,0},2)==0 && EmptyCascades({800,3000,3000,0},1)==0,"cascade 0 is never empty");
        const float nan=std::numeric_limits<float>::quiet_NaN();
        Check(EmptyCascades({800,nan,3000,0},3)==0 && EmptyCascades({nan,3000,3000,0},3)==0,"unreadable ends keep every cascade");
        // An empty cascade keeps its map only while its last render still stands for the view.
        CadenceSettings s;
        CascadeView view;
        view.count=3;view.eye={100,200,300};view.sun={0.3f,0.4f,0.866f};view.cell=7;
        view.rotation={1,0,0,0,1,0,0,0,1};view.slots={6ull<<32,6ull<<32|1,6ull<<32|2,0};
        view.frustum={-1,1,1,-1,5,10000};view.light=100;
        view.cameras={101,102,103,0};view.accumulators={201,202,203,0};
        CascadeCadence c;
        Check(c.StillValid(s,view,4)==0,"before any render nothing is kept");
        c.Plan(s,view);c.Rendered(7,view);
        for (int frame=0;frame<50;++frame) c.Plan(s,view);  // long past any interval
        Check(c.StillValid(s,view,4)==4,"an unchanged view keeps the empty cascade however old its map");
        Check(c.StillValid(s,view,5)==4,"cascade 0 is never kept");
        CascadeView moved=view;moved.eye.x+=s.maxMove+1;
        Check(c.StillValid(s,moved,4)==0,"a move past the limit redraws the empty cascade");
        CascadeView turned=view;turned.rotation={0,1,0,-1,0,0,0,0,1};
        Check(c.StillValid(s,turned,4)==0,"a turn past the limit redraws it");
        CascadeView sun=view;sun.sun.x+=0.001f;
        Check(c.StillValid(s,sun,4)==0,"a sun change redraws it");
        CascadeView cell=view;cell.cell=8;
        Check(c.StillValid(s,cell,4)==0,"a cell change redraws it");
        CascadeView slot=view;slot.slots[2]=6ull<<32|3;
        Check(c.StillValid(s,slot,4)==0,"a different slot redraws it");
        c.Rendered(4,moved);
        Check(c.StillValid(s,moved,4)==4,"after its redraw it is kept again from the new view");
        CascadeView four=view;four.count=4;
        Check(c.StillValid(s,four,4)==0,"a different cascade count keeps nothing");
    }
    {
        // Static shadow cache: which shadow passes draw a caster that may move (fake engine objects).
        alignas(8) std::byte pass[0x48]{},geometry[0x148]{},property[0x38]{};
        const auto put=[](std::byte* at,const void* value){std::memcpy(at,&value,sizeof(value));};
        put(pass+passGeometry,geometry);put(pass+passProperty,property);
        const float transform[16]={1,0,0,0, 0,1,0,0, 0,0,1,0, 100,200,300,1};
        std::memcpy(geometry+geometryWorld,transform,sizeof(transform));
        std::memcpy(geometry+geometryPreviousWorld,transform,sizeof(transform));
        constexpr std::uint64_t skinned=2;
        Check(!MovingCaster(pass,skinned),"an unmoved, unskinned caster comes from the cache");
        float moved[16];std::memcpy(moved,transform,sizeof(moved));moved[12]+=0.5f;
        std::memcpy(geometry+geometryWorld,moved,sizeof(moved));
        Check(MovingCaster(pass,skinned),"a caster whose world transform changed draws every frame");
        std::memcpy(geometry+geometryWorld,transform,sizeof(transform));
        put(geometry+geometrySkin,property);
        Check(MovingCaster(pass,skinned),"a skinned geometry draws every frame");
        put(geometry+geometrySkin,nullptr);
        const std::uint64_t flags=skinned;std::memcpy(property+propertyFlagsOffset,&flags,sizeof(flags));
        Check(MovingCaster(pass,skinned),"a skinned shader property draws every frame");
        put(pass+passGeometry,nullptr);
        Check(MovingCaster(pass,skinned) && MovingCaster(nullptr,skinned),"an unreadable pass draws every frame");
    }
    {
        // Static shadow cache: a held copy goes stale when its casters change.
        int a=0,b=0,c=0,d=0;  // a and b unmoving in the copy, c moving at the build
        const auto build=[&](CacheContents& contents){
            contents.BeginBuild();contents.Built(&b);contents.Built(&a);contents.EndBuild();
        };
        CacheContents same;build(same);
        same.BeginReuse();same.Reused(false,&a);same.Reused(false,&b);same.Reused(true,&c);
        Check(!same.Stale(),"the same casters on the same sides reuse the copy");
        CacheContents started;build(started);
        started.BeginReuse();started.Reused(true,&a);started.Reused(false,&b);started.Reused(true,&c);
        Check(started.Stale(),"a caster in the copy that starts moving makes it stale (its old shadow is in it)");
        CacheContents stopped;build(stopped);
        stopped.BeginReuse();stopped.Reused(false,&a);stopped.Reused(false,&b);stopped.Reused(false,&c);
        Check(stopped.Stale(),"a caster that stops moving makes it stale (it is in neither draw)");
        CacheContents removed;build(removed);
        removed.BeginReuse();removed.Reused(false,&a);removed.Reused(true,&c);
        Check(removed.Stale(),"an unmoving caster gone from the cascade makes it stale");
        CacheContents added;build(added);
        added.BeginReuse();added.Reused(false,&a);added.Reused(false,&b);added.Reused(false,&d);added.Reused(true,&c);
        Check(added.Stale(),"a new unmoving caster makes it stale");
        CacheContents newMoving;build(newMoving);
        newMoving.BeginReuse();newMoving.Reused(false,&a);newMoving.Reused(false,&b);newMoving.Reused(true,&c);newMoving.Reused(true,&d);
        Check(!newMoving.Stale(),"a new moving caster draws on top as usual: the copy still holds");
        same.BeginReuse();same.Reused(false,&a);same.Reused(false,&b);same.Reused(true,&c);
        Check(!same.Stale(),"each reuse starts afresh");
    }
    {
        // Slice guard: a kept cascade whose slice a lamp map reused redraws; nothing else changes.
        const std::array<std::uint64_t,4> slots{6ull<<32,6ull<<32|1,6ull<<32|2,0};
        Check(RedrawReusedSlices(6,slots,3,0b010,6)==2,"a point lamp's map in slice 1 redraws a kept middle cascade");
        Check(RedrawReusedSlices(4,slots,3,0b010,6)==0,"a middle cascade that renders anyway needs nothing");
        Check(RedrawReusedSlices(6,slots,3,0b001,6)==0,"a spot lamp's slice 0 never touches a kept cascade");
        Check(RedrawReusedSlices(6,slots,3,0b110,6)==6,"every reused kept slice redraws");
        Check(RedrawReusedSlices(6,slots,3,0b010,7)==0,"another target's slices are not the sun's");
        Check(RedrawReusedSlices(6,slots,3,~0u&~(1u<<2),6)==2,"without the guard only the far slice may stay kept");
    }
    {
        // VR: bits are only ever added, in whole update windows, and only where the native writer emitted them.
        const std::array<float,9> ahead{1,0,0,0,1,0,0,0,1};
        const float c=std::cos(0.3f),n=std::sin(0.3f);  // about 17 degrees about z
        const std::array<float,9> turned{c,-n,0,n,c,0,0,0,1};
        VrCadenceSettings rules;
        VrFrame in;in.allowed=0xF;in.delay=3;in.sun={0,0.5f,0.8f};in.rotation=ahead;in.cell=7;
        VrCadence vr;
        // Warm up: native {3,5,3,9} rotation, update frames every 3, camera still.
        const std::array<std::uint32_t,4> table{3,5,3,9};
        // The engine's next update frame: frame f updates when f is a multiple of the period.
        const auto next=[](std::int32_t f) { return f%3 ? f+3-f%3 : f; };
        for (std::int32_t f=0;f<12;++f) {
            in.frame=f;in.native=table[f&3];in.nextUpdate=next(f);
            const auto plan=vr.Plan(rules,in);
            // The first two windows fit cascades that have no fit yet.
            if (f>=6) Check(plan.mask==in.native && !plan.forceUpdate,"a still camera adds nothing to the native mask");
        }
        // The head turns; the next frames are not update frames, so nothing is added until one comes.
        in.rotation=turned;in.frame=13;in.native=5;in.nextUpdate=15;
        Check(vr.Plan(rules,in).added==0,"stale cascades wait for the next update frame");
        in.frame=14;in.native=3;
        Check(vr.Plan(rules,in).added==0,"still waiting for the update frame");
        in.frame=15;in.native=9;in.nextUpdate=15;
        auto plan=vr.Plan(rules,in);
        Check(plan.added==0b0110 && plan.mask==0xF,"the update frame adds every stale cascade the writer emits");
        in.frame=16;in.native=3;in.nextUpdate=18;
        Check(vr.Plan(rules,in).mask==0b1111,"the window keeps them through the period");
        in.frame=17;in.native=5;
        Check(vr.Plan(rules,in).mask==0b1111,"until its last (swap) frame");
        in.frame=18;in.native=3;in.nextUpdate=18;
        Check(vr.Plan(rules,in).added==0,"refit cascades are fresh in the next window");
        // Shadow Boost's two-cascade lock: the writer never emits cascades 2 and 3.
        VrCadence locked;
        for (std::int32_t f=0;f<12;++f) { in.frame=f;in.native=3;in.nextUpdate=next(f);in.rotation=(f&1)?turned:ahead;
            Check((locked.Plan(rules,in).mask&~3u)==0,"never a bit the native writer has not emitted"); }
        // Shadow Boost's safe mode, then incomplete cascades, then its live fit wrapper.
        VrCadence guarded;in.rotation=ahead;
        for (std::int32_t f=0;f<9;++f) { in.frame=f;in.native=3;in.nextUpdate=next(f);guarded.Plan(rules,in); }
        in.frame=9;in.native=9;in.nextUpdate=9;in.rotation=turned;in.allowed=0b0011;
        Check((guarded.Plan(rules,in).added&~3u)==0,"an incomplete cascade gets no bit");
        in.frame=12;in.nextUpdate=12;in.allowed=0xF;in.wrapperLive=true;in.rotation=ahead;
        Check(guarded.Plan(rules,in).added==0,"nothing while Shadow Boost's fit wrapper is live");
        in.wrapperLive=false;
        // A teleport forces an update frame, at most once per period.
        VrCadence jump;in.rotation=ahead;in.eye={0,0,0};
        for (std::int32_t f=0;f<12;++f) { in.frame=f;in.native=table[f&3];in.nextUpdate=next(f);jump.Plan(rules,in); }
        in.eye={10000,0,0};in.frame=13;in.native=5;in.nextUpdate=15;
        plan=jump.Plan(rules,in);
        Check(plan.forceUpdate && plan.added==0b1010,"a teleport refits now");
        in.frame=14;in.native=3;in.eye={20000,0,0};
        Check(!jump.Plan(rules,in).forceUpdate,"one forced update per period");
        rules.enabled=false;
        Check(jump.Plan(rules,in).mask==in.native,"switched off, the native mask passes unchanged");
        // CascadeMaxSunTurn=0: this direction's float cosine with itself is just under 1, so an exact
        // compare must decide, or every cascade would be stale on every update frame.
        VrCadenceSettings exact;exact.minSunCosine=1.0f;
        VrCadence still;in.eye={0,0,0};in.rotation=ahead;in.sun={0.553f,0.226f,0.835f};
        for (std::int32_t f=0;f<12;++f) {
            in.frame=f;in.native=table[f&3];in.nextUpdate=next(f);
            const auto steady=still.Plan(exact,in);
            if (f>=6) Check(steady.added==0,"an unchanged sun with CascadeMaxSunTurn=0 adds nothing");
        }
        in.sun.x+=0.001f;in.frame=12;in.native=3;in.nextUpdate=12;
        Check(still.Plan(exact,in).added!=0,"any sun change with CascadeMaxSunTurn=0 refits the waiting cascades");
    }
    {
        // Lamp shadow reuse: a lamp renders until two identical renders without moving casters, then reuses its copy
        // and renders again every interval-th visit, on any change, after a moving caster, or after a long absence.
        const LampRules rules{4,250};
        LampSnapshot still{},moved{};
        { const float turned=0.5f;std::memcpy(moved.bytes.data(),&turned,4); }  // a rotation element far beyond the tolerance
        LampHistory lamp;
        Check(PlanLamp(lamp,still,0,rules)==LampPlan::Render,"a new lamp renders");
        Check(!KeepLampRender(lamp,still,false),"its first render is not copied");
        LampRendered(lamp,still,false,false,0,rules);lamp.lastVisit=0;
        Check(PlanLamp(lamp,still,16,rules)==LampPlan::Render,"without a copy it renders again");
        Check(KeepLampRender(lamp,still,false),"a second identical render without moving casters is copied");
        LampRendered(lamp,still,false,true,0,rules);lamp.lastVisit=16;
        std::uint32_t reuses=0;
        for (std::uint64_t t=32;PlanLamp(lamp,still,t,rules)==LampPlan::Reuse;t+=16) { LampReused(lamp,rules);lamp.lastVisit=t;++reuses; }
        Check(reuses==3,"interval 4: three reused visits, then a render");
        Check(KeepLampRender(lamp,still,false),"each refresh is copied again");
        LampRendered(lamp,still,false,true,0,rules);lamp.lastVisit=96;
        Check(PlanLamp(lamp,moved,112,rules)==LampPlan::Render,"a changed camera, frustum or radius renders");
        Check(!KeepLampRender(lamp,moved,false),"and is not copied until it holds still");
        Check(PlanLamp(lamp,still,96+251,rules)==LampPlan::Render,"after a long absence the copy is not trusted");
        LampHistory busy=lamp;
        Check(!KeepLampRender(busy,still,true),"a render with a moving caster is not copied");
        LampRendered(busy,still,true,false,0,rules);
        Check(PlanLamp(busy,still,112,rules)==LampPlan::Render,"a lamp with a moving caster renders every visit");
        Check(KeepLampRender(busy,still,false),"once nothing moves it is copied again");
        LampHistory phased;LampRendered(phased,still,false,false,0,rules);
        LampRendered(phased,still,false,true,2,rules);phased.lastVisit=0;
        Check(PlanLamp(phased,still,16,rules)==LampPlan::Reuse && (LampReused(phased,rules),phased.lastVisit=16,PlanLamp(phased,still,32,rules))==LampPlan::Render,
            "a phase shortens the first cycle so lamps that settle together spread out");
        const LampRules never{1,250};
        LampHistory always;LampRendered(always,still,false,false,0,never);LampRendered(always,still,false,true,0,never);
        Check(PlanLamp(always,still,0,never)==LampPlan::Render,"interval 1 never reuses");
        // Refresh ages (LampAge): at high frame rates the waits count in time, never fewer frames than the frame counts.
        {
            LampRules aged{};aged.interval=4;aged.stillInterval=16;aged.refreshMs=67.0f;aged.stillRefreshMs=267.0f;
            LampHistory moving{},quiet{};quiet.movers=false;
            Check(LampInterval(moving,aged)==4 && LampInterval(quiet,aged)==16,"without a frame time the frame counts apply");
            aged.frameMs=16.7f;
            Check(LampInterval(moving,aged)==4 && LampInterval(quiet,aged)==16,"at 60 FPS the ages equal the frame counts");
            aged.frameMs=33.3f;
            Check(LampInterval(moving,aged)==4 && LampInterval(quiet,aged)==16,"below 60 FPS a lamp never waits fewer frames");
            aged.frameMs=10.0f;
            Check(LampInterval(moving,aged)==6 && LampInterval(quiet,aged)==26,"at 100 FPS a lamp waits 67 and 267 ms: 6 and 26 frames");
            aged.frameMs=2.0f;
            Check(LampInterval(moving,aged)==33 && LampInterval(quiet,aged)==64,"the wait is capped at 64 frames");
            aged.frameMs=10.0f;aged.stillInterval=4;
            Check(LampInterval(quiet,aged)==6,"a still interval no longer than the moving one (build mode) takes no still age");
            aged.stillInterval=16;aged.refreshMs=0.0f;
            Check(LampInterval(moving,aged)==4 && LampInterval(quiet,aged)==26,"an age of 0 keeps that frame count");
            LampRules single{};single.interval=1;single.refreshMs=67.0f;single.stillRefreshMs=267.0f;single.frameMs=2.0f;
            Check(LampInterval(quiet,single)==1,"interval 1 stays 1 under any age");
            // A still lamp at 100 FPS: 25 reuses between full draws instead of 15.
            LampHistory waiting;aged.refreshMs=67.0f;
            LampRendered(waiting,still,false,false,0,aged);LampRendered(waiting,still,false,true,0,aged);waiting.movers=false;waiting.lastVisit=0;
            std::uint32_t waits=0;
            for (std::uint64_t t=10;PlanLamp(waiting,still,t,aged)==LampPlan::Reuse;t+=10) { LampReused(waiting,aged);waiting.lastVisit=t;++waits; }
            Check(waits==25,"a still lamp at 100 FPS is reused 25 times between full draws");
            Check(LampAgedInterval(4,67.0f,0.0f,64)==4 && LampAgedInterval(4,67.0f,-1.0f,64)==4 &&
                  LampAgedInterval(4,67.0f,std::nanf(""),64)==4 && LampAgedInterval(4,0.0f,10.0f,64)==4,
                  "without a frame time or an age the frame count stands");
            Check(LampAgedInterval(4,67.0f,1e-6f,64)==64 && LampAgedInterval(80,67.0f,1e-6f,64)==80,
                  "a tiny frame time gives the cap, never fewer frames than the frame count");
            // RefreshByTime: the ages are what the frame counts last at 60 FPS, also for counts below the defaults.
            LampRules custom{};custom.interval=2;custom.stillInterval=8;custom.refreshMs=LampAgeOf(2);custom.stillRefreshMs=LampAgeOf(8);
            custom.frameMs=1000.0f/60.0f;
            Check(LampInterval(moving,custom)==2 && LampInterval(quiet,custom)==8,"frame counts below the defaults keep their waits at 60 FPS");
            custom.frameMs=1000.0f/120.0f;
            Check(LampInterval(moving,custom)>=3 && LampInterval(moving,custom)<=4 && LampInterval(quiet,custom)>=15 &&
                  LampInterval(quiet,custom)<=16,"and wait about twice the frames at 120 FPS");
        }
        // Refresh progress (review 2026-11-10): lamps spread over their interval stay spread while the interval follows a
        // wobbling frame time, and one long frame brings forward only the lamps nearest their turn. (Counted in frames,
        // the same 20 lamps ended up on a few frames, and all on one after the long frame.)
        {
            const auto peak=[&](bool hitch) {
                LampRules aged{};aged.interval=4;aged.stillInterval=16;aged.refreshMs=LampAgeOf(4);aged.stillRefreshMs=LampAgeOf(16);
                aged.frameMs=1000.0f/120.0f;
                std::array<LampHistory,20> lamps{};
                for (std::uint32_t i=0;i<lamps.size();++i) {
                    LampRendered(lamps[i],still,false,false,i,aged);lamps[i].movers=false;
                    LampRendered(lamps[i],still,false,true,i,aged);
                }
                std::uint32_t seed=12345,most=0;
                for (int frame=0;frame<4000;++frame) {
                    seed=seed*1103515245u+12345u;
                    const float wobble=1.0f+0.02f*(static_cast<float>(seed>>8&0xFFFF)/32768.0f-1.0f);
                    aged.frameMs=hitch && frame==2000 ? 20.0f : 1000.0f/120.0f*wobble;
                    std::uint32_t renders=0;
                    for (std::uint32_t i=0;i<lamps.size();++i) {
                        auto& lamp=lamps[i];
                        if (PlanLamp(lamp,still,0,aged)==LampPlan::Render) { LampRendered(lamp,still,false,true,i,aged);++renders; }
                        else LampReused(lamp,aged);
                    }
                    if (frame>=1000) most=std::max(most,renders);
                }
                return most;
            };
            Check(peak(false)<=2,"20 still lamps at 120 FPS stay spread while their interval wobbles between 31 and 32 frames");
            Check(peak(true)<=3,"and one long frame does not put them in step");
            LampFrameTime time;
            Check(time.Settled()==0.0f,"no frame time before a frame");
            time.Sample(3.0);
            for (int i=0;i<6;++i) time.Sample(16.7);
            Check(time.Settled()==0.0f,"seven frames are not yet a settled frame time");
            time.Sample(16.7);
            Check(time.Settled()>16.0f && time.Settled()<16.8f,"eight frames settle it, whatever the first one was");
            time.Sample(100.0);
            Check(time.Settled()<18.5f,"one long frame counts as twice the average at most");
            time.Sample(300.0);
            Check(time.Settled()==0.0f,"a gap over 250 ms starts it again");
        }
        // Swaying lamps: within the tolerance of the copied render they still reuse; beyond it they render.
        const auto setFloat=[](LampSnapshot& s,std::size_t offset,float v) { std::memcpy(s.bytes.data()+offset,&v,4); };
        LampSnapshot base{};setFloat(base,0,0.7219516f);setFloat(base,9*4,100.0f);setFloat(base,13*4,1.5f);
        setFloat(base,2*lampMapBytes,500.0f);
        LampSnapshot sway=base;setFloat(sway,0,0.7218795f);setFloat(sway,9*4,100.4f);
        LampSnapshot swung=base;setFloat(swung,0,0.70f);
        LampSnapshot moved2=base;setFloat(moved2,9*4,103.0f);
        LampSnapshot wider=base;setFloat(wider,13*4,1.6f);
        LampSnapshot dimmer=base;setFloat(dimmer,2*lampMapBytes,480.0f);
        const LampTolerance t{};
        Check(LampSame(base,sway,t),"a lamp swaying by 0.0001 and 0.4 units still matches its copy");
        Check(LampDrift(base,swung,t)==0,"a turn of more than about 0.1 degree is a change (rotation element 0)");
        Check(LampDrift(base,moved2,t)==9*4,"a 3-unit move is a change (translation x)");
        Check(LampDrift(base,wider,t)==13*4,"a wider frustum is a change");
        Check(LampDrift(base,dimmer,t)==static_cast<std::ptrdiff_t>(2*lampMapBytes),"a 4% smaller radius is a change");
        LampHistory swaying;LampRendered(swaying,base,false,false,0,rules);
        Check(KeepLampRender(swaying,sway,false,t),"a swaying lamp's second render is copied");
        LampRendered(swaying,base,false,true,0,rules);swaying.lastVisit=0;
        Check(PlanLamp(swaying,sway,16,rules)==LampPlan::Reuse,"and reused while it stays within the tolerance of its copy");
        Check(PlanLamp(swaying,swung,16,rules)==LampPlan::Render,"until it swings further");
        // SplitMovingCasters: a still lamp with a moving caster keeps its unmoving part and draws the moving one on top.
        LampHistory walked;LampRendered(walked,still,true,false,0,rules);walked.lastVisit=0;
        Check(PlanLampSplit(walked,still,16,rules)==LampPlan::SplitBuild,"a still lamp with a moving caster builds a split copy");
        Check(PlanLampSplit(walked,moved,16,rules)==LampPlan::Render,"one that also changed renders as usual");
        LampHistory fresh;
        Check(PlanLampSplit(fresh,still,0,rules)==LampPlan::Render,"a new lamp renders");
        {
            const std::vector<CharacterSpot> atCull{{100,200,0},{-50,0,10}};
            const std::vector<CharacterSpot> standing{{-50,0,10.5f},{100,200,0}}, walked{{100,203,0},{-50,0,10}},
                arrived{{100,200,0},{-50,0,10},{400,0,0}};
            Check(!CharactersMoved(standing,atCull),"characters standing where the lamp last culled keep its copy");
            Check(CharactersMoved(walked,atCull),"a character that walked since the cull redraws the lamp");
            Check(CharactersMoved(arrived,atCull),"a character that came within reach redraws the lamp");
            Check(CharactersMoved(std::vector<CharacterSpot>{},atCull),"characters that left redraw to clear their baked shadow");
            Check(CharactersMoved(standing,std::vector<CharacterSpot>{}),"a character near a lamp culled without one redraws it");
            const std::vector<CharacterSpot> turned{{100,200,0,0.5f},{-50,0,10}}, round{{100,200,0,3.14f}},
                roundAtCull{{100,200,0,-3.14f}};
            Check(CharactersMoved(turned,atCull),"a character that turned in place redraws the lamp");
            Check(!CharactersMoved(round,roundAtCull),"a heading across the half turn is the same heading");
        }
        LampRendered(walked,still,true,true,0,rules);walked.split=true;walked.lastVisit=16;
        std::uint32_t splitReuses=0;
        for (std::uint64_t t=32;PlanLampSplit(walked,still,t,rules)==LampPlan::SplitReuse;t+=16) { LampReused(walked,rules);walked.lastVisit=t;++splitReuses; }
        Check(splitReuses==3,"interval 4: three split reuses, then a build");
        Check(PlanLampSplit(walked,still,walked.lastVisit+16,rules)==LampPlan::SplitBuild,"the refresh builds the split copy again");
        LampHistory left=walked;left.sinceRender=0;left.progress=0;left.moved=false;
        Check(PlanLampSplit(left,still,left.lastVisit+16,rules)==LampPlan::Reuse,"once the moving caster has gone the copy is reused whole");
        LampHistory gone=walked;gone.sinceRender=0;gone.progress=0;
        Check(PlanLampSplit(gone,still,gone.lastVisit+251,rules)==LampPlan::Render,"after a long absence it renders");
        Check(PlanLampSplit(walked,still,walked.lastVisit+16,never)==LampPlan::Render,"interval 1 never splits");
        {
            // A character split's reuse frame (CharacterSplitReusable): a split copy around the same characters, before its
            // refresh.
            LampHistory lamp;LampRendered(lamp,still,false,false,0,rules);LampRendered(lamp,still,false,true,0,rules);lamp.split=true;
            Check(CharacterSplitReusable(lamp,true,rules),"a split copy around the same characters is reused");
            Check(!CharacterSplitReusable(lamp,false,rules),"other characters build it again");
            Check(!CharacterSplitReusable(lamp,true,never),"interval 1 never reuses a split copy");
            LampHistory due=lamp;for (std::uint32_t i=1;i<rules.interval;++i) LampReused(due,rules);
            Check(!CharacterSplitReusable(due,true,rules),"the refresh builds it again");
            LampHistory released=lamp;released.cached=false;
            Check(!CharacterSplitReusable(released,true,rules),"a released copy is never put back");
            // Audit 2026-11-02: a whole render kept as a copy (the lamp back after a camera pan) holds the characters; the
            // next character frame builds instead of putting that copy back and drawing them on top again.
            LampRendered(lamp,still,false,true,0,rules);
            Check(!lamp.split && !CharacterSplitReusable(lamp,true,rules),"a whole render's copy is no split copy");
        }
        {
            // The lamp gap (2026-11-02): a lamp whose last full draw saw nothing moving besides characters waits
            // stillInterval frames between full draws, one with something moving the usual interval.
            LampRules longer=rules;longer.stillInterval=16;
            LampHistory calm;LampRendered(calm,still,false,false,0,longer);calm.movers=false;
            LampRendered(calm,still,false,true,0,longer);calm.lastVisit=0;
            Check(LampInterval(calm,longer)==16 && LampInterval(calm,never)==1,"a still lamp waits 16 frames, none with interval 1");
            std::uint32_t reuses=0;
            for (std::uint64_t t=16;PlanLamp(calm,still,t,longer)==LampPlan::Reuse;t+=16) { LampReused(calm,longer);calm.lastVisit=t;++reuses; }
            Check(reuses==15,"a still lamp is reused 15 times between full draws");
            LampHistory busy=calm;busy.movers=true;busy.sinceRender=0;busy.progress=0;
            reuses=0;
            for (std::uint64_t t=busy.lastVisit+16;PlanLamp(busy,still,t,longer)==LampPlan::Reuse;t+=16) { LampReused(busy,longer);busy.lastVisit=t;++reuses; }
            Check(reuses==3,"a lamp with something moving keeps the usual interval");
            LampRules shorter=rules;shorter.stillInterval=2;
            Check(LampInterval(calm,shorter)==rules.interval,"a still interval below the usual one never shortens it");
            LampHistory calmSplit=calm;calmSplit.split=true;calmSplit.sinceRender=0;calmSplit.progress=0;
            for (int i=0;i<14;++i) LampReused(calmSplit,longer);
            Check(CharacterSplitReusable(calmSplit,true,longer),"a still lamp's split copy is reused up to its own interval");
            LampReused(calmSplit,longer);
            Check(!CharacterSplitReusable(calmSplit,true,longer),"then built again");
            LampHistory spread;LampRendered(spread,still,false,false,0,longer);spread.movers=false;
            LampRendered(spread,still,false,true,20,longer);
            Check(spread.sinceRender==20%15 && spread.progress==(20%15)*LampStep(spread,longer),"fresh still copies spread over their own interval");
        }
        {
            // Lab lamp scheduling (LampBudget, LampQueue; LampSchedule, 2026-11-11): a refresh (only the interval up) may wait
            // for a turn, at most LampMaxWait frames past due; every other full draw goes ahead.
            LampHistory lamp;LampRendered(lamp,still,false,false,0,rules);LampRendered(lamp,still,false,true,0,rules);lamp.lastVisit=0;
            for (int i=0;i<3;++i) LampReused(lamp,rules);
            Check(lamp.waited==0 && LampDue(lamp,rules),"reuses before the turn wait for nothing");
            Check(LampRefreshOnly(lamp,still,16,rules),"a due lamp whose copy stands draws only for its refresh");
            Check(!LampRefreshOnly(lamp,moved,16,rules) && !LampRefreshOnly(lamp,still,16+251,rules),"a changed or long-absent lamp is no mere refresh");
            LampHistory busy=lamp;busy.moved=true;
            LampHistory uncached=lamp;uncached.cached=false;
            LampHistory early=lamp;early.progress=0;
            Check(!LampRefreshOnly(busy,still,16,rules) && !LampRefreshOnly(uncached,still,16,rules) && !LampRefreshOnly(early,still,16,rules),
                  "nor one with a moving caster, without a copy or before its turn");
            Check(!LampRefreshOnly(lamp,still,16,never),"with interval 1 nothing waits");
            LampHistory split=lamp;split.split=true;
            Check(CharacterSplitRefreshOnly(split,true,rules) && !CharacterSplitRefreshOnly(split,false,rules) &&
                  !CharacterSplitRefreshOnly(lamp,true,rules) && !CharacterSplitReusable(split,true,rules),
                  "a split copy around the same characters at its refresh may wait; other characters build it");
            LampReused(lamp,rules);
            Check(lamp.waited==1 && LampDue(lamp,rules),"a due lamp reused has waited a frame and is still due");
            LampReused(lamp,rules);
            Check(lamp.waited==2,"each waited frame counts");
            LampRendered(lamp,still,false,true,0,rules);
            Check(lamp.waited==0 && lamp.progress==0 && lamp.sinceRender==0,"its late draw starts a new interval");
            std::uint32_t reuses=0;
            while (!LampDue(lamp,rules) && reuses<100) { LampReused(lamp,rules);++reuses; }
            Check(reuses==3 && lamp.waited==0,"a whole interval after the late draw");
            LampScheduleRules limits{};
            Check(LampMaxWait(4,limits)==2 && LampMaxWait(16,limits)==8 && LampMaxWait(64,limits)==32 && LampMaxWait(1,limits)==2,
                  "a refresh waits at most half its interval, at least 2 frames");
            limits.latePercent=0;
            Check(LampMaxWait(16,limits)==2,"0% leaves the minimum");
            // lampqueue with its fixed cap as it was until 2026-11-14 (FPS_BENCH_LAMP_QUEUE_PER_FRAME=2, FPS_BENCH_LAMP_MAX_LATE=50).
            LampScheduleRules queue{};queue.queue=true;queue.perFrame=2;queue.queueLatePercent=50;
            Check(LampRefreshSlots(queue,0)==2 && LampRefreshSlots(queue,2)==2,"lampqueue fixed at two: two refreshes a frame, whatever the sun");
            LampScheduleRules budget{};budget.budget=true;
            Check(LampRefreshSlots(budget,0)==4 && LampRefreshSlots(budget,1)==2 && LampRefreshSlots(budget,2)==1 && LampRefreshSlots(budget,3)==0,
                  "lampbudget: of 8 units a cascade takes 3 and a lamp 2: 4, 2 and 1 refreshes with 0, 1 and 2 cascades");
            LampScheduleRules both=budget;both.queue=true;both.perFrame=1;
            Check(LampRefreshSlots(both,0)==1 && LampRefreshSlots(both,2)==1 && LampRefreshSlots(both,3)==0,"both: the smaller limit");
            Check(LampRefreshSlots(LampScheduleRules{},5)==0xFFFFFFFFu,"neither: no limit");
            Check(FarCascadesDrawn(0b111,3)==2 && FarCascadesDrawn(0b001,3)==0 && FarCascadesDrawn(0b101,3)==1 && FarCascadesDrawn(0b1111,4)==2 &&
                  FarCascadesDrawn(0b0011,4)==0 && FarCascadesDrawn(0b11,2)==1 && FarCascadesDrawn(0b1,1)==0 && FarCascadesDrawn(0,0)==0,
                  "the cascades the budget counts are the last two, never the nearest");
            std::array<int,6> lights{};
            const LampWaiting longest{&lights[0],2,5,4}, older{&lights[1],0,15,16}, younger{&lights[2],0,3,16}, moving{&lights[3],0,3,4};
            Check(LampBefore(longest,older) && LampBefore(older,younger) && !LampBefore(younger,older) && !LampBefore(older,older),
                  "turns go to the longest past due, then to the oldest");
            Check(LampBefore(older,moving) && LampBefore(moving,younger),"age counts in a lamp's own intervals");
            std::vector<LampWaiting> due{{&lights[0],0,3,4},{&lights[1],1,4,4},{&lights[2],0,3,4},{&lights[3],2,5,4}};
            LampSchedule schedule;
            Check(schedule.Begin(due,0,queue)==2 && schedule.Turns()==2,"lampqueue hands out two turns");
            Check(schedule.Turn(&lights[3],2,4)==LampTurn::Aged,"a lamp that waited as long as it may draws without one");
            Check(schedule.Peek(&lights[2],0,4)==LampTurn::Wait && schedule.Turn(&lights[2],0,4)==LampTurn::Wait,"a lamp without a turn waits");
            Check(schedule.Peek(&lights[1],1,4)==LampTurn::Draw && schedule.Turns()==2,"a look takes no turn");
            Check(schedule.Turn(&lights[1],1,4)==LampTurn::Draw && schedule.Turn(&lights[0],0,4)==LampTurn::Draw && schedule.Turns()==0,
                  "the lamp waiting longest and then the oldest draw");
            Check(schedule.Turn(&lights[0],0,4)==LampTurn::Wait && schedule.Turn(&lights[4],0,4)==LampTurn::Wait,
                  "a turn is taken once, and a lamp seen first this frame has none");
            LampSchedule off;off.Begin(due,0,LampScheduleRules{});
            Check(!off.On() && off.Turn(&lights[2],0,4)==LampTurn::Draw && off.Turn(&lights[3],9,4)==LampTurn::Draw,"with neither on every refresh draws");
            std::vector<LampWaiting> four{{&lights[0],0,3,4},{&lights[1],0,3,4},{&lights[2],0,3,4},{&lights[3],0,3,4}};
            Check(schedule.Begin(four,1,budget)==2 && schedule.Drawn()==0,"lampbudget: a frame redrawing one cascade has room for two refreshes");
            schedule.Drew();
            Check(schedule.Left()==3 && schedule.Turn(&lights[0],0,4)==LampTurn::Draw,"after a forced draw the first refresh still fits");
            schedule.Drew();
            Check(schedule.Left()==1 && schedule.Turn(&lights[1],0,4)==LampTurn::Wait,"the second no longer does: the forced draw took its units");
            Check(schedule.Begin(four,0,budget)==4 && schedule.Begin(four,2,budget)==1 && schedule.Drawn()==0,
                  "a frame keeping the cascades takes four, one redrawing both one");
            // 26 still lamps at interval 16 (Fort Hagen at night) whose copies settled on three frames.
            LampRules quiet=rules;quiet.stillInterval=16;
            std::array<LampHistory,26> settled{};
            for (std::uint32_t i=0;i<settled.size();++i) {
                LampRendered(settled[i],still,false,false,0,quiet);settled[i].movers=false;
                LampRendered(settled[i],still,false,true,i%3,quiet);
            }
            struct Outcome { std::uint32_t most{}, mostOnCascades{}, longest{}, aged{}, draws{}; };
            const auto run=[&](const LampScheduleRules& rules2,bool alternate) {
                auto lamps=settled;
                std::array<std::uint32_t,26> since{};
                LampSchedule turns;
                Outcome out;
                for (int frame=0;frame<3000;++frame) {
                    std::vector<LampWaiting> waiting;
                    for (auto& lamp:lamps)
                        if (LampDue(lamp,quiet)) waiting.push_back({&lamp,lamp.waited,lamp.sinceRender,LampInterval(lamp,quiet)});
                    const std::uint32_t cascades=alternate ? (frame%2 ? 0u : 2u) : 1u;
                    turns.Begin(waiting,cascades,rules2);
                    std::uint32_t draws=0,aged=0;
                    for (std::size_t i=0;i<lamps.size();++i) {
                        auto& lamp=lamps[i];
                        bool draw=PlanLamp(lamp,still,0,quiet)==LampPlan::Render;
                        if (draw && LampRefreshOnly(lamp,still,0,quiet)) {
                            const auto turn=turns.Turn(&lamp,lamp.waited,LampInterval(lamp,quiet));
                            draw=turn!=LampTurn::Wait;
                            if (turn==LampTurn::Aged) ++aged;
                        }
                        if (draw) {
                            turns.Drew();LampRendered(lamp,still,false,true,0,quiet);++draws;
                            if (frame>=500) out.longest=std::max(out.longest,since[i]+1);
                            since[i]=0;
                        } else {
                            LampReused(lamp,quiet);++since[i];
                        }
                    }
                    if (frame>=500) {
                        out.most=std::max(out.most,draws-aged);
                        if (cascades==2) out.mostOnCascades=std::max(out.mostOnCascades,draws-aged);
                        out.aged+=aged;out.draws+=draws;
                    }
                }
                return out;
            };
            const auto plain=run(LampScheduleRules{},false);
            Check(plain.most>=8 && plain.longest==16 && plain.aged==0,"without a schedule the settled lamps keep refreshing together");
            const auto queued=run(queue,false);
            Check(queued.most<=2 && queued.aged==0 && queued.longest<=16+LampMaxWait(16,queue) && queued.draws>=2500u*26u/(16u+8u),
                  "lampqueue spreads them to two refreshes a frame, none waiting past its limit");
            const auto budgeted=run(budget,true);
            Check(budgeted.mostOnCascades<=1 && budgeted.most<=4 && budgeted.longest<=16+LampMaxWait(16,budget),
                  "lampbudget takes one refresh on frames redrawing both cascades, up to four on the others");
            LampScheduleRules single=queue;single.perFrame=1;
            const auto starved=run(single,false);
            Check(starved.most<=1 && starved.aged>0 && starved.longest<=16+LampMaxWait(16,single)+1,
                  "one refresh a frame cannot keep up with 26 lamps: the oldest draw at their limit, never later");
            // lampqueue's default since 2026-11-14, Draw Calls Reducer 1.0.7's rule: ceil(lamps with copies / interval) + 1 refreshes a
            // frame (LampQueueSlots), and a refresh waits at most its whole interval past due, two intervals from its last full draw.
            Check(LampScheduleRules{}.perFrame==0 && LampScheduleRules{}.queueLatePercent==100,"lampqueue adapts by default");
            const std::vector<std::uint32_t> none{}, fortHagen(24,4u), settledStill(26,16u), mixed{4,4,16,16}, every{1,0}, exact(8,4u);
            Check(LampQueueSlots(none)==1 && LampQueueSlots(fortHagen)==7 && LampQueueSlots(settledStill)==3 && LampQueueSlots(mixed)==2 &&
                  LampQueueSlots(every)==3 && LampQueueSlots(exact)==3,
                  "the sum of 1/interval rounded up, plus one: 24 lamps at 4 frames take 7, 26 at 16 take 3, an exact 2 stays 2 (+1)");
            LampScheduleRules adaptive{};adaptive.queue=true;adaptive.adaptive=LampQueueSlots(fortHagen);
            Check(LampRefreshSlots(adaptive,0)==7 && LampRefreshSlots(adaptive,2)==7,"the cap is the frame's adaptive count");
            Check(LampMaxWait(16,adaptive)==16 && LampMaxWait(4,adaptive)==4 && LampMaxWait(1,adaptive)==2,
                  "alone it lets a refresh wait a whole interval (at least 2 frames)");
            LampScheduleRules mixedRules=adaptive;mixedRules.budget=true;
            Check(LampMaxWait(16,mixedRules)==8,"beside lampbudget its half interval holds");
            // Fort Hagen at night: 24 lamps with something moving (interval 4) whose copies settled on the same frame, then 26 still
            // ones at 16 as above. Each frame the cap is counted from the lamps' intervals, as the lamp loop does.
            const auto runQueue=[&](std::vector<LampHistory> lamps, const LampRules& lampRules, LampScheduleRules rules2, bool adapt) {
                std::vector<std::uint32_t> since(lamps.size(), 0);
                LampSchedule turns;
                Outcome out;
                for (int frame=0;frame<3000;++frame) {
                    std::vector<LampWaiting> waiting;
                    std::vector<std::uint32_t> cached;
                    for (auto& lamp:lamps) {
                        if (lamp.cached) cached.push_back(LampInterval(lamp,lampRules));
                        if (LampDue(lamp,lampRules)) waiting.push_back({&lamp,lamp.waited,lamp.sinceRender,LampInterval(lamp,lampRules)});
                    }
                    if (adapt) rules2.adaptive=LampQueueSlots(cached);
                    turns.Begin(waiting,0,rules2);
                    std::uint32_t draws=0,aged=0;
                    for (std::size_t i=0;i<lamps.size();++i) {
                        auto& lamp=lamps[i];
                        bool draw=PlanLamp(lamp,still,0,lampRules)==LampPlan::Render;
                        if (draw && LampRefreshOnly(lamp,still,0,lampRules)) {
                            const auto turn=turns.Turn(&lamp,lamp.waited,LampInterval(lamp,lampRules));
                            draw=turn!=LampTurn::Wait;
                            if (turn==LampTurn::Aged) ++aged;
                        }
                        if (draw) {
                            turns.Drew();LampRendered(lamp,still,false,true,0,lampRules);++draws;
                            if (frame>=500) out.longest=std::max(out.longest,since[i]+1);
                            since[i]=0;
                        } else {
                            LampReused(lamp,lampRules);++since[i];
                        }
                    }
                    if (frame>=500) { out.most=std::max(out.most,draws-aged);out.aged+=aged;out.draws+=draws; }
                }
                return out;
            };
            std::vector<LampHistory> busyLamps(24);
            for (auto& lamp:busyLamps) { LampRendered(lamp,still,false,false,0,rules);LampRendered(lamp,still,false,true,0,rules); }
            const auto fixedTwo=runQueue(busyLamps,rules,queue,false);
            Check(fixedTwo.aged>0 && fixedTwo.most<=2,"a fixed two a frame cannot keep up with 24 lamps at 4 frames: lamps age");
            const auto adapted=runQueue(busyLamps,rules,adaptive,true);
            Check(adapted.aged==0 && adapted.most<=7 && adapted.longest<=2*4 && adapted.draws>=2500u*24u/8u,
                  "the adaptive cap keeps up: at most 7 a frame, none waits past two intervals, none ages");
            const std::vector<LampHistory> still26(settled.begin(), settled.end());
            const auto stillAdapted=runQueue(still26,quiet,adaptive,true);
            Check(stillAdapted.aged==0 && stillAdapted.most<=3 && stillAdapted.longest<=2*16,
                  "26 settled still lamps at 16 frames: at most 3 a frame, none past two intervals");
            // The hard age cap (FPS_BENCH_LAMP_MAX_AGE_MS, default 500 ms): frames from the lamp loop's frame time.
            const float sixty=1000.0f/60.0f;
            Check(LampScheduleRules{}.maxAgeMs==500.0f && LampCapFrames(500.0f,0.0f)==LampCapFrames(500.0f,sixty) &&
                  LampCapFrames(500.0f,sixty)>=29 && LampCapFrames(500.0f,sixty)<=30 && LampCapFrames(500.0f,8.0f)==62 &&
                  LampCapFrames(100.0f,250.0f)==1 && LampCapFrames(2000.0f,sixty)>=119 && LampCapFrames(0.0f,sixty)==0xFFFFFFFFu,
                  "500 ms is 30 frames at 60 FPS (also before the frame time settles), 62 at 125 FPS, never under one frame");
            LampHistory young;young.sinceRender=27;
            Check(!LampAgeCapped(young,30) && (young.sinceRender=28,!LampAgeCapped(young,30)) && (young.sinceRender=29,LampAgeCapped(young,30)) &&
                  LampAgeCapped(LampHistory{},1) && !LampAgeCapped(young,0xFFFFFFFFu),
                  "a lamp reused 29 times draws on the 30th frame; a one-frame cap draws every frame; no cap, no draw");
            // A small still lamp at 60 FPS: its 16-frame interval stretched to 64 (lampcoverage), then a turn it never gets
            // (lampqueue): it draws only when aged, 32 frames later. 96 frames, 1.6 s; capped, within 500 ms.
            const auto worstGap=[&](bool cap, bool stillLamp) {
                LampHistory lamp;LampRendered(lamp,still,false,false,0,quiet);lamp.movers=!stillLamp;lamp.stretch=4;
                LampRendered(lamp,still,false,true,0,quiet);lamp.lastVisit=0;
                LampSchedule none;
                std::vector<LampWaiting> nobody;
                std::uint32_t gap=0,most=0;
                for (int frame=0;frame<2000;++frame) {
                    none.Begin(nobody,0,queue);  // no turn is ever handed out
                    bool draw=cap && LampAgeCapped(lamp,LampCapFrames(LampScheduleRules{}.maxAgeMs,sixty));
                    if (!draw && PlanLamp(lamp,still,0,quiet)==LampPlan::Render)
                        draw=!LampRefreshOnly(lamp,still,0,quiet) || none.Turn(&lamp,lamp.waited,LampInterval(lamp,quiet))!=LampTurn::Wait;
                    ++gap;
                    if (draw) { most=std::max(most,gap);gap=0;LampRendered(lamp,still,false,true,0,quiet); }
                    else LampReused(lamp,quiet);
                }
                return most;
            };
            Check(worstGap(false,true)==96 && static_cast<float>(worstGap(false,true))*sixty>1590.0f,
                  "uncapped, a small still lamp at 60 FPS goes 96 frames (1.6 s) between full draws");
            Check(static_cast<float>(worstGap(true,true))*sixty<=500.01f && worstGap(true,true)>=29,"capped, it draws within 500 ms");
            Check(worstGap(true,false)==worstGap(false,false) && worstGap(false,false)<29,"a lamp that draws more often than that is untouched");
        }
        {
            // Lab LampCoverage: a lamp's reach on screen, smoothed over about 32 frames, in three sizes with a margin; small and
            // medium lamps' intervals are stretched, bounded by the 64-frame cap.
            const LampPoint eye{0,0,0};
            Check(LampScreenCoverage({100,0,0},500,eye,0.7f)==1.0f,"inside its reach a lamp covers the view");
            const float close=LampScreenCoverage({1500,0,0},512,eye,0.7f), distant=LampScreenCoverage({10000,0,0},512,eye,0.7f);
            Check(close>0.51f && close<0.53f && distant>0.072f && distant<0.074f,"a 512-unit reach spans half the view at 1500 units, 7% at 10000");
            Check(LampScreenCoverage({10000,0,0},512,eye,0.35f)>distant*1.9f,"a narrower view (a scope) makes it larger");
            Check(LampScreenCoverage({10000,0,0},512,eye,0.0f)==distant && LampScreenCoverage({10000,0,0},512,eye,std::nanf(""))==distant,
                  "an unreadable view height counts as about 70 degrees");
            Check(LampScreenCoverage({std::nanf(""),0,0},512,eye,0.7f)==1.0f && LampScreenCoverage({10000,0,0},0.0f,eye,0.7f)==1.0f,
                  "what cannot be measured is no small lamp");
            const LampCoverageRules sizes{};
            LampCoverageState state;
            Check(!LampCoverageSample(state,0.5f,true,sizes) && state.size==LampSize::Large && state.average==0.5f &&
                  LampCoverageStretch(state,sizes)==1,"the first sample sets the size at once; a large lamp keeps its interval");
            int frames=0;
            while (state.size==LampSize::Large && frames<1000) { LampCoverageSample(state,0.05f,false,sizes);++frames; }
            Check(state.size==LampSize::Medium && frames>30 && frames<60 && LampCoverageStretch(state,sizes)==2,
                  "walking away it turns medium after a few dozen frames: twice its interval");
            while (state.size==LampSize::Medium && frames<1000) { LampCoverageSample(state,0.05f,false,sizes);++frames; }
            Check(state.size==LampSize::Small && frames>90 && frames<130 && LampCoverageStretch(state,sizes)==4,"and small further on: four times");
            LampCoverageState edge;LampCoverageSample(edge,0.19f,true,sizes);
            Check(edge.size==LampSize::Medium,"just under the boundary a lamp starts medium");
            std::uint32_t flips=0;
            for (int i=0;i<2000;++i) flips+=LampCoverageSample(edge,i%2 ? 0.17f : 0.23f,false,sizes) ? 1u : 0u;
            Check(flips==0 && edge.size==LampSize::Medium,"a lamp wavering around a boundary keeps its size");
            LampCoverageSample(edge,0.9f,true,sizes);
            Check(edge.size==LampSize::Large && edge.average==0.9f,"back after a long absence it starts again from what it sees");
            Check(!LampCoverageSample(edge,std::nanf(""),false,sizes) && edge.size==LampSize::Large,"an unreadable frame counts as covering the view");
            LampRules quiet=rules;quiet.stillInterval=16;
            LampHistory tiny;tiny.movers=false;tiny.stretch=4;
            Check(LampInterval(tiny,quiet)==64,"a small still lamp waits 64 frames instead of 16");
            tiny.movers=true;
            Check(LampInterval(tiny,quiet)==16,"a small one with something moving 16 instead of 4");
            tiny.stretch=8;tiny.movers=false;
            Check(LampInterval(tiny,quiet)==64,"never more than the 64-frame cap");
            tiny.stretch=1;
            Check(LampInterval(tiny,quiet)==16,"a stretch of 1 changes nothing");
            tiny.stretch=4;
            Check(LampInterval(tiny,never)==1,"interval 1 stays 1 under any stretch");
            Check(LampStretched(80,4,64)==80 && LampStretched(1,4,64)==1 && LampStretched(4,2,64)==8 && LampStretched(40,2,64)==64,
                  "the cap never shortens an interval");
        }
        {
            // SkipOffscreen (2026-11-14): a lamp whose reach lies wholly outside the main camera's side planes lights nothing in view.
            // A camera at `eye` looking along `forward` (up `up`, right `side`), tangents tanX and tanY, as NiCamera::worldToCam holds it:
            // clip x = right . (p - eye) / tanX, y likewise with up, w = forward . (p - eye); row z is any depth row.
            const auto camera=[](LampPoint eye, LampPoint forward, LampPoint up, LampPoint side, float tanX, float tanY) {
                const auto dot=[](LampPoint a, LampPoint b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
                float m[4][4]{};
                for (int k=0;k<3;++k) { m[0][k]=side[k]/tanX; m[1][k]=up[k]/tanY; m[2][k]=forward[k]*0.001f; m[3][k]=forward[k]; }
                m[0][3]=-dot(side,eye)/tanX; m[1][3]=-dot(up,eye)/tanY; m[2][3]=-dot(forward,eye)*0.001f+1.0f; m[3][3]=-dot(forward,eye);
                LampViewPlanes view{};
                view=LampViewOf(m);
                return view;
            };
            // Looking north (+y) from (1000, 2000, 100), z up, x to the right, a 90 by 60 degree view.
            const LampPoint eye{1000,2000,100};
            const auto view=camera(eye,{0,1,0},{0,0,1},{1,0,0},1.0f,0.57735f);
            Check(view.valid,"a perspective camera's matrix gives four side planes");
            Check(!LampSphereOutside(view,{1000,3000,100},300,64),"a lamp ahead is in view");
            Check(LampSphereOutside(view,{1000,1000,100},300,64),"a lamp 1000 units behind with a 300-unit reach is out of view");
            Check(!LampSphereOutside(view,{1000,1700,100},300,64),"one whose reach holds the camera never is");
            Check(!LampSphereOutside(view,{1000,1950,100},300,64),"nor one just behind whose reach reaches past the camera");
            // The right edge is 45 degrees out: 1000 units ahead it is at x = 2000. A sphere at x = 2000+d is out when its distance to
            // the plane, d*cos(45), exceeds its radius and the margin (d over 515).
            Check(LampSphereOutside(view,{2000+600,3000,100},300,64) && !LampSphereOutside(view,{2000+400,3000,100},300,64),
                  "right of the view: out once its whole reach and the margin lie beyond the edge");
            Check(!LampSphereOutside(view,{2300,3000,100},300,64),"a lamp beyond the edge whose reach crosses it is in view");
            Check(LampSphereOutside(view,{1000,3000,100+1000*0.57735f+500},300,64) && !LampSphereOutside(view,{1000,3000,100+1000*0.57735f+300},300,64),
                  "above the view the same, with the narrower vertical tangent (out from 420 units over the edge)");
            Check(!LampSphereOutside(view,{1000,1000,100},300,2000),"a wide margin keeps it");
            Check(!LampSphereOutside(view,{1000,1000,std::nanf("")},300,64) && !LampSphereOutside(view,{1000,1000,100},std::nanf(""),64) &&
                  !LampSphereOutside(view,{1000,1000,100},0.0f,64) && !LampSphereOutside(view,{1000,1000,100},300,std::nanf("")),
                  "anything unreadable counts as in view");
            // Another heading: looking east-south-east and a little down, where no row is an axis.
            const float c=0.6f, s=0.8f;  // forward (c, -s, 0) rotated down by asin(0.28): keep the axes orthonormal
            const LampPoint f{c*0.96f,-s*0.96f,-0.28f}, u{c*0.28f,-s*0.28f,0.96f}, r{-s,-c,0};
            const auto turned=camera(eye,f,u,r,0.8f,0.45f);
            Check(turned.valid && !LampSphereOutside(turned,{eye[0]+f[0]*2000,eye[1]+f[1]*2000,eye[2]+f[2]*2000},50,64),
                  "turned: a lamp straight ahead is in view");
            Check(LampSphereOutside(turned,{eye[0]-f[0]*800,eye[1]-f[1]*800,eye[2]-f[2]*800},200,64),"turned: one behind is not");
            Check(LampSphereOutside(turned,{eye[0]+f[0]*1000+r[0]*1500,eye[1]+f[1]*1000+r[1]*1500,eye[2]+f[2]*1000+r[2]*1500},200,64) &&
                  !LampSphereOutside(turned,{eye[0]+f[0]*1000+r[0]*700,eye[1]+f[1]*1000+r[1]*700,eye[2]+f[2]*1000+r[2]*700},200,64),
                  "turned: far to the right is out (edge at 800 units at that depth), near the edge in");
            // Matrices the test refuses: orthographic (w row 0, 0, 0, 1), not finite, a w row that is not a unit axis.
            float ortho[4][4]{{0.01f,0,0,0},{0,0.01f,0,0},{0,0,0.001f,0},{0,0,0,1}};
            Check(!LampViewOf(ortho).valid,"an orthographic matrix is refused");
            float broken[4][4]{{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,1,0,std::nanf("")}};
            Check(!LampViewOf(broken).valid,"a matrix with a NaN is refused");
            float scaled[4][4]{{1,0,0,0},{0,0,1,0},{0,0.001f,0,0},{0,3,0,0}};
            Check(!LampViewOf(scaled).valid,"a w row three units long is refused");
            Check(!LampSphereOutside(LampViewPlanes{},{0,-10000,0},1,0),"without planes nothing is out of view");
        }
        {
            // Lab LampMovedObjects (2026-11-14): a followed object that moves under a copy is drawn on top until it has not moved for
            // the settle time; then the copies that left it out build again with it in place.
            const std::array<float,4> bound{100,200,50,30};
            const std::array<float,9> turn{1,0,0,0,1,0,0,0,1};
            Check(!LampObjectMoved(bound,turn,bound,turn,0.002f),"the same place has not moved");
            Check(!LampObjectMoved(bound,turn,{100.4f,200,50,30},turn,0.002f) && LampObjectMoved(bound,turn,{100.6f,200,50,30},turn,0.002f),
                  "half a unit of bound is noise, more is a move");
            std::array<float,9> swung=turn;swung[1]=0.01f;
            Check(LampObjectMoved(bound,turn,bound,swung,0.002f) && LampObjectMoved(bound,turn,{std::nanf(""),200,50,30},turn,0.002f),
                  "a turn in place (a door on its hinge) or an unreadable bound is a move");
            LampMovedObject door{7,bound,turn,1000};
            Check(!LampObjectSettled(door,bound,swung,1100,1000,0.002f) && door.changedAt==1100 && door.turn==swung,
                  "a door still swinging restarts its quiet time");
            Check(!LampObjectSettled(door,bound,swung,2000,1000,0.002f),"999 ms after its last move it is still a mover");
            Check(LampObjectSettled(door,bound,swung,2100,1000,0.002f),"1000 ms without a move: settled");
            // Lab LampActor3D: a character's 3D hashed by its nodes; an equipment swap (a new node) changes it, the same nodes do not.
            struct Node { std::vector<const Node*> kids; };
            const auto kids=[](const Node* node) { return node->kids; };
            Node hand, armor, helmet, newHelmet, body, root;
            body.kids={&hand,&armor,nullptr};
            root.kids={&body,&helmet};
            const auto before=LampTreeHash(&root,kids);
            Check(before==LampTreeHash(&root,kids),"the same 3D hashes the same");
            root.kids={&body,&newHelmet};
            const auto swapped=LampTreeHash(&root,kids);
            Check(swapped!=before,"a swapped helmet changes the hash");
            root.kids={&body};
            Check(LampTreeHash(&root,kids)!=swapped && LampTreeHash(&root,kids)!=before,"a removed piece too");
            Check(LampTreeHash(static_cast<const Node*>(nullptr),kids)==LampTreeHash(static_cast<const Node*>(nullptr),kids),"no 3D hashes alike");
            Node chain[600];
            for (int i=0;i<599;++i) chain[i].kids={&chain[i+1]};
            const auto capped=LampTreeHash(&chain[0],kids,512);
            chain[598].kids={&hand};
            Check(LampTreeHash(&chain[0],kids,512)==capped,"past the node cap nothing counts");
        }
        {
            // LazyCullList: the lamps' culling list's adds are kept aside only while few frames have a reader.
            LampListPolicy list;
            Check(!list.Frame(true),"the culling list starts as the game fills it: nothing is kept aside");
            int frames=0;
            while (!list.Frame(false) && frames<100) ++frames;
            Check(frames>=5 && frames<=8,"after a few frames without a reader its adds are kept aside");
            Check(list.Frame(true) && list.Frame(false) && list.Frame(false),"a reader now and then keeps them aside");
            for (int i=0;i<4;++i) list.Frame(true);
            Check(!list.Frame(true),"readers on most frames end it");
            for (int i=0;i<2;++i) list.Frame(false);
            Check(!list.Frame(false) && list.Share()<0.6f && list.Share()>0.4f,"and a few quiet frames do not start it again at once");
            Check(list.Frame(false),"one more does (the share of frames with a reader is under 40% again)");
        }
        // Automatic mode: engages after two lamp-heavy windows, holds through short dips, lets go after 120 light ones.
        // The default since 1.0.8: from two lamps; one alone does not engage it, and it lets go after 30 s without any.
        {
            const LampAutoRules few{};
            LampAuto pair;
            Check(!pair.Window(1,few) && !pair.Window(1,few) && !pair.Engaged(),"one shadowed lamp does not engage it");
            Check(!pair.Window(2,few) && pair.Window(2,few) && pair.Engaged(),"two lamps in two windows engage it");
            for (int i=0;i<200;++i) pair.Window(1,few);
            Check(pair.Engaged(),"it holds while a lamp stays in view");
            for (int i=0;i<119;++i) pair.Window(0,few);
            Check(pair.Engaged() && pair.Window(0,few) && !pair.Engaged(),"120 windows without a lamp let it go");
        }
        const LampAutoRules autoRules{6,3,2,120};  // the rule until 1.0.7 (AutoLamps=6: lamp shadow mods only)
        LampAuto automatic;
        Check(!automatic.Window(2,autoRules) && !automatic.Engaged(),"the game's own few lamps never engage it");
        Check(!automatic.Window(25,autoRules) && !automatic.Engaged(),"one heavy window is not enough");
        Check(automatic.Window(25,autoRules) && automatic.Engaged(),"two heavy windows in a row engage it");
        for (int i=0;i<119;++i) automatic.Window(1,autoRules);
        Check(automatic.Engaged(),"it holds through 119 light windows (about 30 s)");
        automatic.Window(4,autoRules);
        for (int i=0;i<119;++i) automatic.Window(0,autoRules);
        Check(automatic.Engaged(),"a window with a middling count restarts the light stretch");
        Check(automatic.Window(0,autoRules) && !automatic.Engaged(),"120 light windows in a row let it go");
        LampAuto flicker;
        for (int i=0;i<10;++i) flicker.Window(i%2 ? 25 : 0,autoRules);
        Check(!flicker.Engaged(),"alternating heavy and empty windows never engage it");
        // The copies' budget (2026-11-18): a player's CacheMegabytes wins; automatic scales 256 MB by the maps' area and takes at
        // most half of the video memory the game has left.
        constexpr std::uint64_t mb=std::uint64_t{1}<<20;
        Check(LampCopyBudget(300,4096,8000*mb,7990*mb)==300*mb,"an explicit CacheMegabytes wins over the size and the free memory");
        Check(LampCopyBudget(0,2048,0,0)==256*mb && LampCopyBudget(0,0,0,0)==256*mb,"automatic at 2048 (or not known yet): 256 MB");
        Check(LampCopyBudget(0,4096,0,0)==1024*mb && LampCopyBudget(0,1024,0,0)==64*mb,"automatic follows the maps' area");
        Check(LampCopyBudget(0,4096,8000*mb,7000*mb)==500*mb,"at most half of the free video memory");
        Check(LampCopyBudget(0,4096,8000*mb,2000*mb)==1024*mb,"plenty free: the scaled size");
        Check(LampCopyBudget(0,2048,6000*mb,6100*mb)==0,"over the budget already: no copies (the lamps draw as usual)");
        // Travel frees every copy: into or out of an interior, or a jump of more than two exterior cells; walking on does not.
        Check(LampTravel(true,false,true,0) && LampTravel(true,true,false,0) && LampTravel(true,true,true,0),"a door frees the copies");
        Check(LampTravel(true,false,false,9000.0f*9000.0f) && !LampTravel(true,false,false,4100.0f*4100.0f),
              "fast travel frees them, walking into the next exterior cell does not");
        Check(!LampTravel(false,true,true,100.0f) && LampTravel(false,false,false,9000.0f*9000.0f),
              "the same cell is no travel, unless the player jumped before the cell changed");
        Check(LampTravel(true,false,false,std::numeric_limits<float>::quiet_NaN()),"an unreadable place counts as travel");
        // Copies' memory: least recently seen go first; the current lamp and lamps still in view are never released.
        int a{},b{},c{};
        const std::vector<LampCopy> copies{{&a,16,10},{&b,16,5},{&c,16,20}};
        bool fits=false;
        auto out=LampEvictions(copies,&c,16,64,1000,250,fits);
        Check(fits && out.empty(),"room left: nothing released");
        out=LampEvictions(copies,&c,16,48,1000,250,fits);
        Check(fits && out.size()==1 && out[0]==&b,"the least recently seen copy goes first");
        out=LampEvictions(copies,&b,32,48,1000,250,fits);
        Check(fits && out.size()==2 && out[0]!=&b && out[1]!=&b,"the lamp being copied keeps its own");
        out=LampEvictions(copies,&c,80,64,1000,250,fits);
        Check(!fits && out.empty(),"a copy larger than the budget is refused without releasing anything");
        const std::vector<LampCopy> inView{{&a,16,990},{&b,16,5},{&c,16,995}};
        out=LampEvictions(inView,&c,16,48,1000,250,fits);
        Check(fits && out.size()==1 && out[0]==&b,"a copy out of view goes to make room");
        out=LampEvictions(inView,&c,32,48,1000,250,fits);
        Check(!fits && out.empty(),"copies of lamps still in view stay and the new copy is refused");
    }
    {
        // Lab LampVerify (LampCache.h, 2026-12-03): a verified refresh sums its cull's registrations into a set and compares it with the
        // set of the full cull its copy was drawn from. Keys: geometry, property, sub-index, map and where the geometry stands.
        const std::array<float,16> place{0.995f,0,0,0, 0,0.995f,0,0, 0,0,0.995f,0, 1000.3f,-2000.6f,350.5f,1.0f};
        std::uint64_t a{},b{},c{},again{},d{};
        Check(LampVerifyKey(0x1000,0x2000,0,0,place,a) && LampVerifyKey(0x1010,0x2000,0,0,place,b) &&
              LampVerifyKey(0x1000,0x2000,0,1,place,c) && LampVerifyKey(0x1000,0x2000,0,0,place,again) && a==again,
              "the same geometry, property, sub-index, map and place give the same key");
        Check(a!=b && a!=c,"another geometry or the other map gives another key");
        Check(LampVerifyKey(0x1000,0x2008,0,0,place,d) && d!=a,"another shader property gives another key");
        Check(LampVerifyKey(0x1000,0x2000,1,0,place,d) && d!=a,"another sub-index gives another key");
        auto moved=place;moved[12]+=3.0f;
        Check(LampVerifyKey(0x1000,0x2000,0,0,moved,d) && d!=a,"a caster at rest three units away changes its key");
        auto turned=place;turned[0]=0.9f;turned[1]=0.3f;
        Check(LampVerifyKey(0x1000,0x2000,0,0,turned,d) && d!=a,"a caster turned in place changes its key");
        auto noise=place;noise[12]+=0.05f;noise[5]=0.9953f;
        Check(LampVerifyKey(0x1000,0x2000,0,0,noise,d) && d==a,"float noise inside the grid keeps the key");
        auto lanes=place;lanes[3]=123.0f;lanes[7]=-5.0f;
        Check(LampVerifyKey(0x1000,0x2000,0,0,lanes,d) && d==a,"the rotation rows' unused lanes are not part of the key");
        auto broken=place;broken[13]=std::numeric_limits<float>::quiet_NaN();
        Check(!LampVerifyKey(0x1000,0x2000,0,0,broken,d),"a transform that is not finite gives no key");
        broken=place;broken[14]=2.0e9f;
        Check(!LampVerifyKey(0x1000,0x2000,0,0,broken,d),"an absurd position gives no key");
        LampVerifySet one{},other{},twice{},swapped{},fewer{};
        for (const auto key:{a,b,c}) LampVerifyAdd(one,key);
        for (const auto key:{c,a,b}) LampVerifyAdd(other,key);
        Check(one==other && one.count==3,"a set does not depend on the order of its registrations");
        twice=one;LampVerifyAdd(twice,a);
        Check(!(twice==one) && twice.count==4,"a registration made twice counts twice");
        LampVerifyKey(0x1000,0x2008,0,0,place,d);
        for (const auto key:{a,b,d}) LampVerifyAdd(swapped,key);
        Check(!(swapped==one),"one registration exchanged for another changes the set");
        for (const auto key:{a,b}) LampVerifyAdd(fewer,key);
        Check(!(fewer==one),"a missing registration changes the set");
        // Which due refreshes are verified: the copy's own set, every 4th refresh in full, none later than 2000 ms after a full draw.
        const LampVerifyRules verifyRules{};
        Check(verifyRules.every==4 && verifyRules.maxMs==2000,"the defaults: every 4th refresh in full, 2 s at most");
        LampVerifyState state{};
        Check(LampVerifyChoose(state,10,100,verifyRules)==LampVerifyChoice::NoRecord,"without a recorded set a refresh draws in full");
        LampVerifyRecord(state,true,true,one,10,100);
        Check(state.recorded && state.verified==0 && state.copiedAt==10 && state.drawnAt==100 && state.set==one,
              "a copy taken from a recorded full draw keeps its cull's set");
        Check(LampVerifyChoose(state,11,200,verifyRules)==LampVerifyChoice::NoRecord,"a set stands only for the copy it was taken with");
        std::vector<LampVerifyChoice> choices;
        for (int refresh=0;refresh<4;++refresh) {
            const auto choice=LampVerifyChoose(state,10,200,verifyRules);
            choices.push_back(choice);
            if (choice==LampVerifyChoice::Verify) ++state.verified;
        }
        Check(choices==std::vector<LampVerifyChoice>{LampVerifyChoice::Verify,LampVerifyChoice::Verify,LampVerifyChoice::Verify,
                                                     LampVerifyChoice::Every},"three refreshes verified, the fourth drawn in full");
        state.verified=0;
        Check(LampVerifyChoose(state,10,100+1999,verifyRules)==LampVerifyChoice::Verify &&
              LampVerifyChoose(state,10,100+2000,verifyRules)==LampVerifyChoice::Age,"2000 ms after its full draw a lamp draws in full");
        Check(LampVerifyChoose(state,10,99,verifyRules)==LampVerifyChoice::Age,"a clock before the full draw counts as too old");
        Check(LampVerifyChoose(state,10,200,LampVerifyRules{1,2000})==LampVerifyChoice::Every,"every 1: no refresh is verified");
        LampVerifyRecord(state,false,true,one,12,300);
        Check(!state.recorded && LampVerifyChoose(state,12,400,verifyRules)==LampVerifyChoice::NoRecord,"a draw that kept no copy records nothing");
        LampVerifyRecord(state,true,false,one,12,300);
        Check(!state.recorded,"an unsure recording records nothing");
        // The outcome: the caller's doubts first, then a moving caster, then the sets.
        Check(LampVerifyJudge(one,other,false,false)==LampVerifyOutcome::Clean,"the same set, nothing moving: clean");
        Check(LampVerifyJudge(one,fewer,false,false)==LampVerifyOutcome::Dirty,"another set: dirty");
        Check(LampVerifyJudge(one,other,true,false)==LampVerifyOutcome::Moving,"a moving caster draws in full even with the same set");
        Check(LampVerifyJudge(one,other,true,true)==LampVerifyOutcome::Unsure && LampVerifyJudge(one,fewer,false,true)==LampVerifyOutcome::Unsure,
              "anything unsure draws in full whatever the sets say");
        // A verified refresh restarts its interval as a refresh that kept its copy does, but keeps the copy's snapshot.
        const LampRules lampRules{4,250};
        LampSnapshot copied{},drifted{};
        { const float small=0.001f;std::memcpy(drifted.bytes.data(),&small,4); }  // within the rotation tolerance (0.002)
        LampHistory history;
        LampRendered(history,copied,false,false,0,lampRules);
        LampRendered(history,copied,false,true,0,lampRules);
        for (int guard=0;guard<16 && !LampDue(history,lampRules);++guard) LampReused(history,lampRules);
        Check(LampDue(history,lampRules) && LampRefreshOnly(history,drifted,0,lampRules),"the lamp's refresh is due for nothing else");
        LampHistory verified=history,rendered=history;
        LampVerifyState counted{};counted.recorded=true;
        LampVerified(verified,counted,lampRules);
        LampRendered(rendered,drifted,false,true,0,lampRules);
        Check(verified.progress==rendered.progress && verified.sinceRender==rendered.sinceRender && verified.waited==0 &&
              verified.cached && !verified.moved,"a verified refresh restarts the interval as a refresh that kept its copy");
        Check(verified.snapshot==copied && rendered.snapshot==drifted,"it keeps the copy's snapshot, which a render replaces");
        Check(counted.verified==1 && !LampDue(verified,lampRules),"it is counted, and the next refresh is an interval away");
        // The self-check's turns: every 8th clean verify.
        Check(LampVerifyCheckTurn(8,8) && LampVerifyCheckTurn(16,8) && !LampVerifyCheckTurn(7,8) && !LampVerifyCheckTurn(0,8) &&
              !LampVerifyCheckTurn(8,0),"every 8th clean verify is checked, and none with the check off");
    }
    // Two cameras as elements of one array: as two separate locals that are never read, MSVC 19.40 /O2 gave both the same
    // stack slot once this function had grown (2026-11-10, seen in the listing: cameraA$ = cameraB$), so "another camera"
    // compared equal and this test failed although PointLightPosition was right.
    int cameras[2]{},reads{};
    const int& cameraA=cameras[0];
    const int& cameraB=cameras[1];
    const Vec3 snapshot{1,2,3}, live{4,5,6};
    auto reader=[&reads,live](const int*) { ++reads;return live; };
    Check(Exact(PointLightPosition(LightSnapshot,&cameraA,&cameraA,snapshot,reader),snapshot) && reads==0,
        "same-camera snapshot avoids native position read");
    Check(Exact(PointLightPosition(LightSnapshot,&cameraA,&cameraB,snapshot,reader),live) && reads==1,
        "changed camera uses live position");
    Check(Exact(PointLightPosition(0,&cameraA,&cameraA,snapshot,reader),live) && reads==2,
        "disabled snapshot reads live position");
    {
        // Full-map cascade fit: the engine's texel-snapped box grown to the whole map on the same grid.
        const OrthoBox fit{-1000.0f, 1400.0f, 1000.0f, -600.0f, 150.0f, 5000.0f};
        const auto grown = GrowToMap(fit, 2.0f, 1200, 800, 2048, 0.1f);
        Check(grown && grown->box.left == -1848.0f && grown->box.right == 2248.0f && grown->box.bottom == -1848.0f &&
              grown->box.top == 2248.0f && grown->width == 2048 && grown->height == 2048,
              "a 1200x800-texel cascade grows to the 2048-texel map on its texel grid");
        Check(grown && std::abs(grown->box.farPlane - 5485.0f) < 1e-3f && grown->box.nearPlane == 150.0f,
              "its far plane gets 10% of the depth range as slack");
        Check(!GrowToMap(fit, 2.0f, 2100, 800, 2048, 0.1f) && !GrowToMap(fit, 0.0f, 1200, 800, 2048, 0.1f) &&
              !GrowToMap(OrthoBox{1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 2.0f}, 1.0f, 1, 1, 2048, 0.1f),
              "a rectangle wider than the map, no texel size or an inverted box grows nothing");
        Check(!GrowToMap(OrthoBox{-5000.0f, 5000.0f, 1000.0f, -600.0f, 150.0f, 5000.0f}, 2.0f, 1200, 800, 2048, 0.1f),
              "a box wider than its rectangle says is not the engine's fit");
        // Projection rows: the grown range maps its edges to the old edges' clip values, in either convention.
        const std::array<float, 3> axis{0.0f, 1.0f, 0.0f}, origin{10.0f, 20.0f, 30.0f};
        const auto clip = [&](const std::array<float, 4>& row, float x) {
            const std::array<float, 3> p{origin[0] + axis[0]*x + 7.0f, origin[1] + axis[1]*x, origin[2] + axis[2]*x - 3.0f};
            return row[0]*p[0] + row[1]*p[1] + row[2]*p[2] + row[3];
        };
        for (const float sign : {1.0f, -1.0f}) {
            const float a = sign * 2.0f / 400.0f, b = sign * -0.5f;
            const std::array<float, 4> row{a*axis[0], a*axis[1], a*axis[2], b - a*(axis[0]*origin[0]+axis[1]*origin[1]+axis[2]*origin[2])};
            Check(RowAlong(row, axis) && std::abs(clip(row, -100.0f) + sign) < 1e-5f && std::abs(clip(row, 300.0f) - sign) < 1e-5f,
                  "the test row is an orthographic row of its axis");
            const auto wide = GrowRow(row, axis, origin, -100.0f, 300.0f, -300.0f, 500.0f);
            Check(std::abs(clip(wide, -300.0f) + sign) < 1e-5f && std::abs(clip(wide, 500.0f) - sign) < 1e-5f &&
                  std::abs(clip(wide, 100.0f)) < 1e-5f, "the grown row maps the new edges to the old edges' clip values");
        }
        Check(!RowAlong({0.0f, 0.01f, 0.003f, 0.0f}, axis) && !RowAlong({0.0f, 0.0f, 0.0f, 1.0f}, axis),
              "a row off its axis or without one is refused");
        // Cull planes: the low side's normal is the axis, the high side's its negation; growing moves their constants.
        const std::array<float, 3> right{1.0f, 0.0f, 0.0f}, at{5.0f, 0.0f, 0.0f};
        const std::array<float, 4> low{1.0f, 0.0f, 0.0f, 5.0f - 50.0f}, high{-1.0f, 0.0f, 0.0f, -(5.0f + 70.0f)};
        Check(IsSidePlane(low, right, at, -50.0f, 1.0f, 0.01f) && IsSidePlane(high, right, at, 70.0f, -1.0f, 0.01f) &&
              !IsSidePlane(low, right, at, -40.0f, 1.0f, 0.01f) && !IsSidePlane(high, right, at, 70.0f, 1.0f, 0.01f),
              "box side planes are recognized by normal, side and place");
        const auto lowWide = MoveSidePlane(low, -50.0f, -80.0f, 1.0f), highWide = MoveSidePlane(high, 70.0f, 90.0f, -1.0f);
        const auto inside = [](const std::array<float, 4>& plane, float x) { return plane[0]*x - plane[3] >= 0.0f; };
        Check(!inside(low, -60.0f) && inside(lowWide, -60.0f) && !inside(lowWide, -90.0f) &&
              !inside(high, 80.0f) && inside(highWide, 80.0f) && !inside(highWide, 100.0f),
              "moved side planes take in the grown box and nothing beyond it");
    }
    {
        // Lab LampSlices (LabExperiments.h): its name, SetTextureDepth's and SetupGeometry's operands as 1.10.163 has them (Ghidra
        // Combined r700/r701), the order of the refusals, and the binding's self-check.
        using lab::Experiment;
        Check(lab::ParseExperiments("lampslices")==1u<<static_cast<unsigned>(Experiment::LampSlices) &&
              static_cast<unsigned>(Experiment::LampSlices)>static_cast<unsigned>(Experiment::LampCoverage) &&
              lab::experimentNames[static_cast<std::size_t>(Experiment::LampSlices)]=="lampslices","lampslices is a known experiment after the lamp scheduling ones");
        std::array<std::uint8_t,0x59> depth{
            0x49,0x63,0xC0, 0x4C,0x8D,0x0D,0xE6,0x06,0x4B,0x04, 0x4C,0x63,0x84,0x81,0x54,0x0F,0x00,0x00, 0x8B,0x0D,0xAC,0x27,0xA0,0x04,
            0x65,0x48,0x8B,0x04,0x25,0x58,0x00,0x00,0x00, 0x4D,0x69,0xC0,0x98,0x00,0x00,0x00, 0x4F,0x8B,0x0C,0x08, 0x48,0x8B,0x04,0xC8,
            0x41,0xB8,0x20,0x0B,0x00,0x00, 0x49,0x8B,0x04,0x00, 0x48,0x85,0xC0, 0x75,0x07, 0x48,0x8B,0x05,0x32,0xBC,0x4A,0x04,
            0x48,0x05,0x70,0x1B,0x00,0x00, 0x44,0x8B,0xC2, 0x4E,0x39,0x8C,0xC0,0xE0,0x03,0x00,0x00, 0x74,0x35};
        Check(lab::PatternBytes(lab::setTextureDepthPattern)==depth.size(),"the SetTextureDepth pattern covers its first 0x59 bytes");
        lab::DepthViewSite site{};
        Check(lab::ParseSetTextureDepth(depth.data(),0x1D31FF0,site) && site.views==0x61E26E0 && site.idMap==0xF54 &&
              site.tlsIndex==0x67347B4 && site.defaultContext==0x61DDC68,
              "SetTextureDepth gives the srViewDepth column, the id map, _tls_index and pDefaultContext");
        Check(site.views-lab::depthTargetView==0x61E2658,"the view column is RendererData's depthStencilTargets +0x88");
        auto stride=depth;
        stride[0x24]=0x90;
        lab::DepthViewSite refused{};
        Check(!lab::ParseSetTextureDepth(stride.data(),0x1D31FF0,refused) && refused.views==0,"another table stride refuses SetTextureDepth");
        auto moved=depth;
        moved[0x06]=0xE7;
        Check(lab::ParseSetTextureDepth(moved.data(),0x1D31FF0,refused) && refused.views==0x61E26E1,"the table's address comes from the code");
        // NG 1.10.984's SetTextureDepth (0x171F170), the later builds' layout: the same operands, other places.
        std::array<std::uint8_t,0x5A> later{
            0x49, 0x63, 0xC0, 0x4C, 0x8D, 0x0D, 0x66, 0xC2, 0x04, 0x02, 0x41, 0xB8, 0x20, 0x0B, 0x00, 0x00, 0x48, 0x63, 0x8C, 0x81, 0x84, 0x0F, 0x00, 0x00,
            0x48, 0x69, 0xC1, 0x98, 0x00, 0x00, 0x00, 0x8B, 0x0D, 0x33, 0x85, 0x59, 0x02, 0x4E, 0x8B, 0x0C, 0x08, 0x65, 0x48, 0x8B, 0x04, 0x25, 0x58, 0x00,
            0x00, 0x00, 0x48, 0x8B, 0x04, 0xC8, 0x49, 0x8B, 0x0C, 0x00, 0x48, 0x85, 0xC9, 0x75, 0x07, 0x48, 0x8B, 0x0D, 0xE2, 0x5A, 0xF0, 0x01, 0x48, 0x81,
            0xC1, 0x70, 0x1B, 0x00, 0x00, 0x44, 0x8B, 0xC2, 0x4E, 0x39, 0x8C, 0xC1, 0xE0, 0x03, 0x00, 0x00, 0x74, 0x38};
        Check(lab::PatternBytes(lab::setTextureDepthLaterPattern)==later.size(),"the later SetTextureDepth pattern covers its first 0x5A bytes");
        lab::DepthViewSite laterSite{};
        Check(lab::ParseSetTextureDepthLater(later.data(),0x171F170,laterSite) && laterSite.views==0x376B3E0 && laterSite.idMap==0xF84 &&
              laterSite.tlsIndex==0x3CB76C8 && laterSite.defaultContext==0x3624C98,
              "the later layout gives NG's srViewDepth column, id map, _tls_index and pDefaultContext");
        Check(!lab::ParseSetTextureDepthLater(depth.data(),0x1D31FF0,refused) && !lab::ParseSetTextureDepth(later.data(),0x171F170,refused),
              "each layout refuses the other");
        auto laterStride=later;
        laterStride[0x1B]=0x90;
        Check(!lab::ParseSetTextureDepthLater(laterStride.data(),0x171F170,refused),"another table stride refuses the later layout");
        const std::array<std::uint8_t,0x36> binds{
            0x4C,0x8D,0x3D,0x8D,0xCE,0xF8,0x00, 0xBA,0x04,0x00,0x00,0x00, 0x49,0x8B,0xCF, 0xF3,0x49,0x0F,0x2A,0xC0, 0x44,0x8B,0xC3,
            0xF3,0x0F,0x5E,0xC8, 0xF3,0x41,0x0F,0x11,0x4A,0x08, 0xE8,0x2E,0xF1,0x46,0xFF, 0x44,0x8B,0xC3, 0xBA,0x05,0x00,0x00,0x00,
            0x49,0x8B,0xCF, 0xE8,0x1E,0xF1,0x46,0xFF};
        Check(lab::PatternBytes(lab::lampBindPattern)==binds.size(),"the lamp bind pattern covers both binds");
        lab::LampBindSite bindSite{};
        Check(lab::ParseLampBinds(binds.data(),0x28C2E9C,bindSite) && bindSite.manager==0x384FD30 && bindSite.firstCall==0x1D31FF0 &&
              bindSite.secondCall==0x1D31FF0,"SetupGeometry binds t4 and t5 through SetTextureDepth on gRenderTargetManager");
        auto slot=binds;
        slot[0x2A]=0x06;
        Check(!lab::ParseLampBinds(slot.data(),0x28C2E9C,bindSite),"a bind of another slot refuses the site");
        using lab::SliceRefusal;
        lab::LampSliceFacts spot{};
        spot.geometry=spot.array=true;
        spot.maps=spot.lightMaps=1;
        Check(lab::LampSliceRefusal(spot)==SliceRefusal::None,"a plain spot lamp at slice 0 is bound");
        lab::LampSliceFacts omni=spot;
        omni.maps=omni.lightMaps=2;
        omni.slices={0,1};
        Check(lab::LampSliceRefusal(omni)==SliceRefusal::None,"an omni lamp at slices 0 and 1 is bound");
        auto swapped=omni;
        swapped.slices={1,0};
        auto high=spot;
        high.slices={2,0};
        auto changed=omni;
        changed.lightMaps=1;
        auto none=spot;
        none.maps=none.lightMaps=0;
        auto three=omni;
        three.maps=three.lightMaps=3;
        Check(lab::LampSliceRefusal(swapped)==SliceRefusal::Slices && lab::LampSliceRefusal(high)==SliceRefusal::Slices &&
              lab::LampSliceRefusal(changed)==SliceRefusal::Slices && lab::LampSliceRefusal(none)==SliceRefusal::Slices &&
              lab::LampSliceRefusal(three)==SliceRefusal::Slices,"a map off its own slice, or a map count that changed, keeps the put-back");
        auto all=swapped;
        all.volumetric=all.godray=true;
        all.geometry=all.array=false;
        Check(lab::LampSliceRefusal(all)==SliceRefusal::Volumetric,"a volumetric lamp is refused first");
        all.volumetric=false;
        Check(lab::LampSliceRefusal(all)==SliceRefusal::Godray,"then a godray emitter");
        all.godray=false;
        Check(lab::LampSliceRefusal(all)==SliceRefusal::Geometry,"then a lamp without a light volume");
        all.slices={0,1};
        Check(lab::LampSliceRefusal(all)==SliceRefusal::Geometry,"the light volume before the slices");
        all.geometry=true;
        Check(lab::LampSliceRefusal(all)==SliceRefusal::Array,"then an array that is not the copy's source");
        all.array=true;
        Check(lab::LampSliceRefusal(all)==SliceRefusal::None,"with nothing against it the lamp is bound");
        lab::SliceBinding binding;
        int lampA=0,lampB=0;
        Check(binding.Finish()==lab::SliceBinding::End::Idle && !binding.Holds(&lampA) && !binding.Holds(nullptr),"nothing bound, nothing to check");
        binding.Bind(&lampA);
        Check(binding.Holds(&lampA) && !binding.Holds(&lampB),"the bound lamp is the one its pass is compared with");
        Check(binding.Finish()==lab::SliceBinding::End::Missed && !binding.Holds(&lampA),"a bound lamp whose pass took no view is a miss");
        binding.Bind(&lampB);
        binding.Swapped();
        binding.Swapped();
        Check(binding.swaps.load()==2 && binding.Finish()==lab::SliceBinding::End::Swapped,"a stencil pre-pass and the light pass bind twice");
        binding.Bind(&lampA);
        Check(binding.swaps.load()==0 && binding.Holds(&lampA),"a new binding starts its own count");
        binding.Forget();
        Check(!binding.Holds(&lampA) && binding.Finish()==lab::SliceBinding::End::Idle,"a binding whose copy went is not checked");
    }
    {
        // The lab parallel sun cull (ShadowHooks.cpp psc): the engine's walk over an arena of culler pages (the copies' order), the
        // jobs' claim order, and the self-check's comparisons of two cullers.
        using namespace lab;
        const auto put = [](std::byte* at, std::size_t offset, auto value) { std::memcpy(at+offset, &value, sizeof(value)); };
        std::vector<std::vector<std::byte>> pages(3, std::vector<std::byte>(culler::bytes+8));
        std::array<std::byte*,3> element{};
        for (std::size_t i=0;i<3;++i) { element[i]=pages[i].data();put(element[i],culler::count,static_cast<std::uint32_t>(i+1)); }
        put(element[0],culler::bytes,reinterpret_cast<std::uintptr_t>(element[1]));
        put(element[1],culler::bytes,reinterpret_cast<std::uintptr_t>(element[2]));
        put(element[2],culler::bytes,std::uintptr_t{0});
        std::array<std::byte,0x38> arena{};
        put(arena.data(),0x00,reinterpret_cast<std::uintptr_t>(element[0]));
        put(arena.data(),0x08,reinterpret_cast<std::uintptr_t>(element[2]+culler::bytes));
        put(arena.data(),0x10,reinterpret_cast<std::uintptr_t>(element[2]));
        put(arena.data(),0x20,reinterpret_cast<std::uintptr_t>(element[2]+culler::bytes));
        put(arena.data(),0x28,reinterpret_cast<std::uintptr_t>(element[0]));
        put(arena.data(),0x30,std::uint32_t{3});
        std::vector<const std::byte*> found;
        Check(ArenaElements(arena.data(),16,found) && found.size()==3 && found[0]==element[0] && found[1]==element[1] && found[2]==element[2],
              "the arena walk visits every culler page in the engine's order");
        found.clear();
        Check(!ArenaElements(arena.data(),2,found),"an arena longer than the limit is refused");
        std::array<std::byte,0x38> empty{};
        found.clear();
        Check(ArenaElements(empty.data(),16,found) && found.empty(),"an empty arena has no elements");
        put(element[1],culler::count,std::uint32_t{0x201});
        found.clear();
        Check(!ArenaElements(arena.data(),16,found),"a culler counting more than 0x200 entries is refused");
        put(element[1],culler::count,std::uint32_t{2});
        std::array<std::atomic<std::uint32_t>,4> states{};
        const auto stateOf=[&states](int i) -> std::atomic<std::uint32_t>& { return states[static_cast<std::size_t>(i)]; };
        states[0]=job::queued;states[1]=job::idle;states[2]=job::queued;states[3]=job::queued;
        Check(ClaimQueued(stateOf,0,4,true)==3 && states[3]==job::running,"a helper takes the last queued cascade");
        Check(ClaimQueued(stateOf,0,4,false)==0 && states[0]==job::running,"the calling thread takes the first");
        Check(ClaimQueued(stateOf,1,4,false)==2,"a waiting caller helps with the next later job, past a kept (idle) cascade");
        Check(ClaimQueued(stateOf,0,4,true)==-1 && ClaimQueued(stateOf,0,4,false)==-1,"no job is claimed twice");
        {
            // Racing claims: every queued job goes to exactly one thread.
            std::array<std::atomic<std::uint32_t>,4> race{};
            const auto raceOf=[&race](int i) -> std::atomic<std::uint32_t>& { return race[static_cast<std::size_t>(i)]; };
            for (int round=0;round<200;++round) {
                for (auto& state:race) state.store(job::queued);
                std::array<std::atomic<int>,4> owners{};
                std::vector<std::thread> threads;
                for (int t=0;t<3;++t) threads.emplace_back([&,t] {
                    for (int i;(i=ClaimQueued(raceOf,0,4,t!=0))>=0;) owners[static_cast<std::size_t>(i)].fetch_add(1);
                });
                for (auto& thread:threads) thread.join();
                bool once=true;
                for (auto& owner:owners) once=once && owner.load()==1;
                Check(once,"racing claims give every job to exactly one thread");
            }
        }
        std::vector<std::byte> a(culler::bytes),b(culler::bytes);
        put(a.data(),culler::count,std::uint32_t{6});
        put(b.data(),culler::count,std::uint32_t{6});
        Check(VerdictDifferences(a.data(),b.data())==0 && EntryDifferences(a.data(),b.data())==0,"equal cullers do not differ");
        b[culler::records+3*5]=std::byte{1};
        Check(VerdictDifferences(a.data(),b.data())==1 && EntryDifferences(a.data(),b.data())==1,"one entry's verdict differs");
        b[culler::records+3*5]=std::byte{0};
        b[culler::records+3*5+1]=std::byte{1};
        Check(VerdictDifferences(a.data(),b.data())==0 && EntryDifferences(a.data(),b.data())==1,
              "an always-visible byte is no verdict, but a child's record differs");
        b[culler::records+3*5+1]=std::byte{0};
        b[culler::bounds+(16+1)*4+0x30]=std::byte{7};  // entry 5's radius: block 1, lane 1, fourth row
        Check(VerdictDifferences(a.data(),b.data())==0 && EntryDifferences(a.data(),b.data())==1,"a child's bound differs");
        b[culler::bounds+(16+1)*4+0x30]=std::byte{0};
        b[culler::objects+5*8]=std::byte{1};
        Check(EntryDifferences(a.data(),b.data())==1,"a child's object differs");
        b[culler::objects+5*8]=std::byte{0};
        b[culler::records+9*5]=std::byte{1};
        Check(VerdictDifferences(a.data(),b.data())==0 && EntryDifferences(a.data(),b.data())==0,
              "records past the count (the walk writes in fours) are not compared");
        put(b.data(),culler::count,std::uint32_t{7});
        Check(VerdictDifferences(a.data(),b.data())==7 && EntryDifferences(a.data(),b.data())==7,"different counts count every entry");
    }
    // FullMapFit coverage-turn acceptance and sun-heavy next-frame prediction for rain phase alignment.
    {
        CadenceSettings s{};
        s.midInterval = 2;
        s.farInterval = 4;
        s.maxWaiting = 2;
        s.minTurnCosine = std::cos(2.0f * 0.0174532925f);
        s.coveredMinTurnCosine = std::cos(15.0f * 0.0174532925f);
        CascadeView v{};
        v.count = 3;
        v.eye = {0, 0, 0};
        v.sun = {0, 0, -1};
        v.sunPrevious = {0, 0, -1};
        v.sunBlendProgress = 1.0f;
        v.rotation = {1, 0, 0, 0, 1, 0, 0, 0, 1};
        v.frustum = {-1, 1, 1, -1, 1, 100};
        v.splitEnds = {1000, 3000, 10000, 0};
        v.light = 1;
        v.cell = 1;
        v.slots = {1, 2, 3, 0};
        v.cameras = {10, 11, 12, 0};
        v.accumulators = {20, 21, 22, 0};
        CascadeCadence c;
        Check(c.Plan(s, v) == 0, "first frame draws all cascades");
        c.Rendered(7, v);
        Check(!c.NextHeavy(s, v), "frame 2 after full render is light (mid interval 2, far 4)");
        // Rotate 10 degrees around Z: refused without coveredMask, accepted with coveredMask for mid & far.
        const float a10 = 10.0f * 0.0174532925f;
        CascadeView v10 = v;
        v10.rotation = {std::cos(a10), -std::sin(a10), 0, std::sin(a10), std::cos(a10), 0, 0, 0, 1};
        Check(c.Plan(s, v10, 0) == 0, "10-degree turn refused without FullMapFit coverage");
        c.Reset();
        c.Plan(s, v);
        c.Rendered(7, v);
        Check(c.Plan(s, v10, 0b110u) == 0b110u, "10-degree turn kept when FullMapFit covers mid and far cascades");
        c.Rendered(1, v10);
        Check(c.NextHeavy(s, v10), "frame 3 after frame-1 full render is heavy (mid cascade due)");
        // Rotate 20 degrees: refused even with coveredMask (15-degree cap protects behind-camera Umbra casters).
        const float a20 = 20.0f * 0.0174532925f;
        CascadeView v20 = v;
        v20.rotation = {std::cos(a20), -std::sin(a20), 0, std::sin(a20), std::cos(a20), 0, 0, 0, 1};
        c.Reset();
        c.Plan(s, v);
        c.Rendered(7, v);
        Check(c.Plan(s, v20, 0b110u) == 0, "20-degree turn refits even with coverage to respect 15-degree cap");
    }
    // 1.1.0 audit regression checks: CharactersMoved 1-to-1 & departures, LampDrift infinity, CacheContents duplicate pass,
    // EmptyCascades zero ends, FindShaderMapEntry zero capacity, NeededSites VR render guard.
    {
        const std::array<CharacterSpot, 2> two{{ {0, 0, 0, 0}, {50, 0, 0, 0} }};
        const std::array<CharacterSpot, 2> swapped{{ {50, 0, 0, 0}, {0, 0, 0, 0} }};
        const std::array<CharacterSpot, 2> dupNow{{ {0, 0, 0, 0}, {0.1f, 0, 0, 0} }};
        const std::array<CharacterSpot, 1> one{{ {0, 0, 0, 0} }};
        const std::span<const CharacterSpot> none{};
        Check(!CharactersMoved(none, none), "no characters before or after did not move");
        Check(!CharactersMoved(swapped, two), "reordered still characters match 1-to-1");
        Check(CharactersMoved(none, one), "character leaving lamp reach counts as moved");
        Check(CharactersMoved(one, two), "one of two characters leaving lamp reach counts as moved");
        Check(CharactersMoved(one, none), "character entering lamp reach counts as moved");
        Check(CharactersMoved(dupNow, two), "two characters collapsing onto one old spot fails 1-to-1 match");

        LampSnapshot infA{}, infB{};
        const float inf = std::numeric_limits<float>::infinity();
        std::memcpy(infA.bytes.data() + lampMaxMaps * lampMapBytes, &inf, sizeof(inf));
        Check(LampDrift(infA, infB, LampTolerance{}) >= 0, "infinite lamp radius vs finite counts as drift");

        CacheContents cache;
        const int gA = 1, gB = 2;
        cache.BeginBuild();
        cache.Built(&gA);
        cache.Built(&gB);
        cache.EndBuild();
        cache.BeginReuse();
        cache.Reused(false, &gA);
        cache.Reused(false, &gA);  // duplicate pass cannot mask missing gB
        Check(cache.Stale(), "duplicate pass of gA cannot mask missing gB in CacheContents");
        cache.BeginReuse();
        cache.Reused(false, &gB);
        cache.Reused(false, &gA);
        Check(!cache.Stale(), "exact unmoving set in any order is not stale");

        Check(EmptyCascades({0, 0, 0, 0}, 3) == 0, "unknown all-zero splitEnds marks no cascade empty");
        const ShaderMapTable dummyMap{0, 8, 16};
        std::array<std::byte, 32> dummyShader{};
        const std::byte* fakeEntries = dummyShader.data();
        std::memcpy(dummyShader.data(), &fakeEntries, sizeof(fakeEntries));
        Check(FindShaderMapEntry(nullptr, dummyMap, 1) == nullptr, "null shader returns null");
        Check(FindShaderMapEntry(dummyShader.data(), dummyMap, 1) == nullptr, "zero capacity shader map returns null");

        InstallNeeds vrCad{};
        vrCad.cadence = true;
        vrCad.vr = true;
        Check(!NeededSites(vrCad)[3], "VR never requests desktop SunRender site 3");

        // 1.1.1 SkipOffscreen regression: wider 128-unit margin and spot farPlane reach keep near-edge lamps in view.
        const float persp[4][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 1, 0}};  // 90-degree frustum along +Z
        const auto frustum = LampViewOf(persp);
        Check(frustum.valid, "90-degree perspective matrix yields valid frustum planes");
        // Lamp at x = 600, z = 400 -> distance outside right plane (x=z) is (600-400)/sqrt(2) ~= 141.4 units.
        // With niLightRadius=256 and margin=128 it is inside; with tiny radius=20 it is outside; extending reach via farPlane=256 keeps it inside.
        Check(!LampSphereOutside(frustum, {600.0f, 0.0f, 400.0f}, 256.0f, 128.0f), "spot light kept when farPlane reach reaches view");
        Check(LampSphereOutside(frustum, {600.0f, 0.0f, 400.0f}, 10.0f, 128.0f), "tiny radius far outside plane skips");
        Check(!LampSphereOutside(frustum, {600.0f, 0.0f, 400.0f}, 20.0f, 128.0f), "128-unit margin keeps lamp 141.4u out with r=20");

        // 1.1.1 OcclusionCull 3-way policy (0=off, 1=exteriors, 2=auto via Precombines Baker) & scene-generation tracking.
        Check(!LampOcclusionAllowed(0, false, true), "mode 0 keeps occlusion culling off even in trusted exteriors");
        Check(LampOcclusionAllowed(1, false, false), "mode 1 enables occlusion culling in exteriors");
        Check(!LampOcclusionAllowed(1, true, true), "mode 1 never enables occlusion culling in interiors");
        Check(!LampOcclusionAllowed(2, false, false), "mode 2 stays off without Precombines Baker trust");
        Check(LampOcclusionAllowed(2, false, true), "mode 2 activates automatically in trusted exterior cells");
        Check(!LampOcclusionAllowed(2, true, true), "mode 2 stays off in interiors even if trusted");
        std::uint64_t gen = 0;
        bool hasGen = false;
        Check(!LampSceneGenerationChanged(gen, hasGen, 7), "initial Precombines Baker generation does not trigger reset");
        Check(!LampSceneGenerationChanged(gen, hasGen, 7), "unchanged Precombines Baker generation does not trigger reset");
        Check(LampSceneGenerationChanged(gen, hasGen, 8), "advanced Precombines Baker generation triggers lamp cache reset");
        Check(!LampSceneGenerationChanged(gen, hasGen, 8), "subsequent poll on same generation does not repeat reset");

        // 1.1.3 Unrendered cascade cleanup: any gathered (non-skipped) cascade omitted from Render's mask must be cleared.
        Check(UnrenderedCascadeMask(3, 0, 7) == 0, "all 3 cascades rendered leaves nothing unrendered");
        Check(UnrenderedCascadeMask(3, 6, 1) == 0, "skipped middle and far cascades with near rendered leaves nothing unrendered");
        Check(UnrenderedCascadeMask(3, 4, 1) == 2, "gathered middle cascade omitted from render mask is flagged for clear");
        Check(UnrenderedCascadeMask(3, 0, 0) == 7, "entirely skipped render flags all 3 gathered cascades for clear");
        Check(UnrenderedCascadeMask(0, 0, 0) == 0, "zero cascades leaves nothing unrendered");
    }
    std::cout << checks << " optimization/property checks passed\n";
}
