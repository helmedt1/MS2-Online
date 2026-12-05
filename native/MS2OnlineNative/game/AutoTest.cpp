#include "AutoTest.h"
#include <windows.h>
#include <cmath>
#include <cwchar>
#pragma warning(push)
#pragma warning(disable : 4005 4309 4369)  // предупреждения в коде SDK Dumper-7
#include "Engine_classes.hpp"
#include "Sparta_classes.hpp"
#pragma warning(pop)
#include "../Log.h"
#include "Enemies.h"
#include "Unreal.h"

using namespace SDK;

namespace game
{
    namespace
    {
        constexpr const char* AttackAction = "/Game/Sparta/Core/Input/Actions/IA_Attack_Primary.IA_Attack_Primary";
        constexpr const char* DodgeAction = "/Game/Sparta/Core/Input/Actions/IA_Dodge.IA_Dodge";
        constexpr const char* AimPressAction = "/Game/Sparta/Core/Input/Actions/IA_Action_Aiming_Press.IA_Action_Aiming_Press";
        constexpr const char* AimHoldAction = "/Game/Sparta/Core/Input/Actions/IA_Action_Aiming_Hold.IA_Action_Aiming_Hold";
        constexpr const char* AimReleaseAction = "/Game/Sparta/Core/Input/Actions/IA_Action_Aiming_Release.IA_Action_Aiming_Release";
        constexpr const char* SidearmPressAction = "/Game/Sparta/Core/Input/Actions/IA_Sidearm_Primary_Press.IA_Sidearm_Primary_Press";
        constexpr const char* SidearmReleaseAction = "/Game/Sparta/Core/Input/Actions/IA_Sidearm_Primary_Release.IA_Sidearm_Primary_Release";
        constexpr double AimDrawTime = 1.0, AimAfterShot = 1.2;  // с, сценарий shoot: достать оружие; ждать после выстрела
        constexpr double MenuSettle = 8.0;      // с: меню найдено — дать ему открыться (заставки, подсказки)
        constexpr double HostTeleportDelay = 20.0;  // с после подключения гостя: гость успевает появиться в мире
        constexpr double HostFarDistance = 4000.0;  // см: враг дальше — хост переносится к нему
        constexpr double HostStopDistance = 1500.0; // см: на таком расстоянии от врага появляется хост
        constexpr double GuestFarDistance = 6000.0; // см: врага рядом нет — гость просится к хосту
        constexpr double GuestTeleportEvery = 30.0; // с
        constexpr double AttackDistance = 300.0;    // см
        constexpr double AttackEvery = 1.2;         // с
        constexpr double DefaultDuration = 120.0;   // с: бой гостя
        constexpr double ProgressEvery = 5.0;       // с: строка в лог

        enum class Phase { WaitMenu, Settle, WaitWorld, WaitGuest, Fight, Done };
        Phase phase = Phase::WaitMenu;
        double phaseStart = 0, lastMenuSearch = 0, lastTeleport = 0, lastAttack = 0, lastProgress = 0, lastSearch = -100;
        bool hostTeleported = false;
        int attacks = 0;
        double walked = 0, lastPos[3] = {}, fightStart = 0;
        constexpr double LeaveAfter = 110.0;
        bool hostLeft = false;  // сценарий hostleave: хост уже вышел  // с боя: сценарий leave — гость выходит из сессии
        bool havePos = false;
        ASpartaAICharacter* target = nullptr;
        int32_t targetIndex = -1;
        double targetDistance = 0;

        void SetPhase(Phase next, double now)
        {
            phase = next;
            phaseStart = now;
        }

        double Duration()
        {
            const wchar_t* found = wcsstr(GetCommandLineW(), L"-ms2autotime=");
            return found ? _wtof(found + 13) : DefaultDuration;
        }

        bool InGameWorld()
        {
            UWorld* world = UWorld::GetWorld();
            return world && world->GetName() != "L_MainMenu";
        }

        // Сценарий -ms2scenario=aggro: игроки рядом и не атакуют, цель врагов назначается фазами (хост, фантом, хост, фантом).
        // Цель не зависит от расстояния, поэтому поведение одних и тех же врагов можно сравнивать. Игроки неуязвимы только здесь
        constexpr double AggroSetup = 35.0;     // с от начала боя: хост и гость на местах
        constexpr double AggroTail = 5.0;       // с: последний итог успевает в лог до закрытия
        constexpr double AggroTeleportFar = 2000.0, AggroTeleportStop = 800.0;  // см
        constexpr double GuestToHostAt = 25.0;  // с от начала боя: хост уже перенёсся
        constexpr int AggroPhases = 4;
        int aggroPhase = -1;
        bool guestMoved = false;
        constexpr double SkinTestAt = 10.0;  // с от начала боя
        bool skinTested = false, clothTested = false;

        bool AggroScenario()
        {
            static const bool aggroScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=aggro") != nullptr;
            return aggroScenario;
        }

        // Сценарий -ms2scenario=far: хост стоит на месте, гость уходит от него и потом дерётся там. Вдали от хоста враги вели себя иначе (тест 06.11).
        // Игроки неуязвимы, чтобы успеть далеко уйти
        // Сценарий -ms2scenario=pvp: хост стоит, гость (захватчик, -ms2role=invader) бьёт его фантома
        bool PvpScenario()
        {
            static const bool pvpScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=pvp") != nullptr;
            return pvpScenario;
        }

        bool FarScenario()
        {
            static const bool farScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=far") != nullptr;
            return farScenario;
        }
        constexpr double FarWalkStart = 25.0, FarWalkEnd = 85.0;  // с от начала боя
        constexpr double FarWalkDistance = 12000.0;  // см: дальше карта кончается, гость проваливался под мир на 430 м (автотест 06.11)
        double farHeading = 0, farOrigin[2] = {};
        bool farHeadingSet = false;

        // Идти, обходя препятствия: автотест шёл к цели по прямой и застревал (тест 06.11). Стоим на месте — шаг вбок, по очереди в разные стороны
        constexpr double StuckCheckEvery = 1.5, StuckMoved = 80.0, SideStepTime = 1.0;  // с, см, с
        constexpr int StuckBeforeHelp = 5;
        double stuckCheckAt = 0, sideUntil = 0, stuckPos[2] = {};
        double sideSign = 1.0;
        int stuckCount = 0;

        void MoveAvoiding(const AutoContext& c, const FVector& own, const FVector& direction)
        {
            if (c.now >= stuckCheckAt)
            {
                double dx = own.X - stuckPos[0], dy = own.Y - stuckPos[1];
                bool first = stuckCheckAt == 0;
                stuckCheckAt = c.now + StuckCheckEvery;
                stuckPos[0] = own.X;
                stuckPos[1] = own.Y;
                if (!first && dx * dx + dy * dy < StuckMoved * StuckMoved)
                {
                    sideUntil = c.now + SideStepTime;
                    sideSign = -sideSign;
                    stuckCount++;
                    if (FarScenario() && stuckCount >= StuckBeforeHelp)
                    {
                        farHeading += 70.0;
                        stuckCount = 0;
                    }
                    else if (stuckCount >= StuckBeforeHelp)
                    {
                        stuckCount = 0;
                        Log("автотест: гость застрял, прошу перенос к хосту");
                        c.command("ms2 tohost");
                    }
                }
                else if (!first)
                {
                    stuckCount = 0;
                }
            }
            FVector move = direction;
            if (c.now < sideUntil) move = FVector{ -direction.Y * sideSign, direction.X * sideSign, 0.0 };
            c.pawn->AddMovementInput(move, 1.0f, false);
        }

        // Разведка: атрибуты в начале боя и при каждой смене меша (оболочка ↔ истинное обличие)
        void KeepAlive(APawn* pawn)
        {
            USpartaHealthComponent* health = static_cast<ASpartaCharacter*>(pawn)->HealthComponent;
            if (health) SetHealth(health, MaxHealthValue(health));
        }

        void HostAggroPhases(const AutoContext& c)
        {
            double elapsed = c.now - fightStart - AggroSetup;
            if (elapsed < 0) return;
            double length = (Duration() - AggroSetup - AggroTail) / AggroPhases;
            int phaseNow = static_cast<int>(elapsed / length);
            if (phaseNow == aggroPhase) return;
            aggroPhase = phaseNow;
            if (phaseNow >= AggroPhases)
            {
                c.setAggro(-1, "");
                return;
            }
            int mode = phaseNow % 2;
            Log("автотест: замер, фаза %d из %d, цель — %s, %.0f с", phaseNow + 1, AggroPhases, mode == 0 ? "хост" : "фантом", length);
            c.setAggro(mode, std::string(mode == 0 ? "цель хост" : "цель фантом") + ", фаза " + std::to_string(phaseNow + 1));
        }

        void Finish(double now)
        {
            Log("автотест: конец — бой %.0f с, ударов %d, пройдено %.1f м", now - fightStart, attacks, walked / 100.0);
            SetPhase(Phase::Done, now);
        }

        // Хост: перенестись к врагу, если он далеко, иначе бой не начнётся (где стоит сохранение — неизвестно)
        void HostTick(const AutoContext& c)
        {
            if (hostTeleported || c.now - fightStart < HostTeleportDelay) return;
            if (c.now - lastSearch < 5.0) return;
            lastSearch = c.now;
            double distance = 0;
            ASpartaAICharacter* enemy = NearestHostileEnemy(c.pawn, distance);
            if (!enemy)
            {
                Log("автотест: хост — врагов в мире нет");
                return;
            }
            hostTeleported = true;
            FVector own = c.pawn->K2_GetActorLocation();
            FVector to = enemy->K2_GetActorLocation();
            Log("автотест: хост — ближайший враг %s в %.1f м", enemy->Class->GetName().c_str(), distance / 100.0);
            double farDistance = AggroScenario() ? AggroTeleportFar : HostFarDistance;
            double stopDistance = AggroScenario() ? AggroTeleportStop : HostStopDistance;
            if (distance <= farDistance) return;
            double k = (distance - stopDistance) / distance;
            FVector place{ own.X + (to.X - own.X) * k, own.Y + (to.Y - own.Y) * k, to.Z + 100.0 };
            bool ok = c.pawn->K2_TeleportTo(place, FRotator{});
            Log("автотест: хост перенесён к врагу: %s", ok ? "да" : "нет");
        }

        // Гость: идти к ближайшему врагу и бить
        void GuestTick(const AutoContext& c)
        {
            FVector own = c.pawn->K2_GetActorLocation();
            if (havePos)
            {
                double dx = own.X - lastPos[0], dy = own.Y - lastPos[1];
                double step = sqrt(dx * dx + dy * dy);
                if (step < 500.0) walked += step;  // больше — телепорт
            }
            lastPos[0] = own.X;
            lastPos[1] = own.Y;
            lastPos[2] = own.Z;
            havePos = true;
            // Сценарий leave: гость выходит из сессии посреди боя — у хоста враги и билеты возвращаются к одиночной игре
            static const bool leaveScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=leave") != nullptr;
            static bool left = false;
            if (leaveScenario && !left && c.now - fightStart >= LeaveAfter)
            {
                left = true;
                Log("автотест: гость выходит из сессии (сценарий leave)");
                c.command("ms2 leave");
            }
            if (left)
            {
                // Дальше гость стоит: просьбы о переносе к хосту вне сессии не нужны
                if (c.now - fightStart >= Duration()) Finish(c.now);
                return;
            }

            // Сценарий far: сначала уйти от хоста, по прямой от места, где стоим
            double fromOrigin = farHeadingSet ? sqrt((own.X - farOrigin[0]) * (own.X - farOrigin[0]) + (own.Y - farOrigin[1]) * (own.Y - farOrigin[1])) : 0.0;
            if (FarScenario() && c.now - fightStart >= FarWalkStart && c.now - fightStart < FarWalkEnd && fromOrigin < FarWalkDistance)
            {
                if (!farHeadingSet)
                {
                    farHeadingSet = true;
                    farHeading = c.pawn->K2_GetActorRotation().Yaw;
                    farOrigin[0] = own.X;
                    farOrigin[1] = own.Y;
                    Log("автотест: гость уходит от хоста");
                }
                double yaw = farHeading * 3.14159265358979 / 180.0;
                FVector direction{ cos(yaw), sin(yaw), 0.0 };
                if (c.pawn->Controller) c.pawn->Controller->SetControlRotation(FRotator{ 0.0, farHeading, 0.0 });
                MoveAvoiding(c, own, direction);
                if (c.now - lastProgress >= ProgressEvery)
                {
                    lastProgress = c.now;
                    Log("автотест: гость идёт, пройдено %.1f м", walked / 100.0);
                }
                return;
            }
            double farDistance = FarScenario() ? 30000.0 : GuestFarDistance;
            if (c.now - lastSearch >= 0.5)
            {
                lastSearch = c.now;
                // Сценарий pvp: цель — фантом враждебного игрока (захватчик бьёт хоста)
                if (PvpScenario())
                {
                    // Фантом — призыв BP_Shell_Summon (наследник ASpartaAICharacter)
                    target = c.pvpTarget && c.pvpTarget->IsA(ASpartaAICharacter::StaticClass()) ? static_cast<ASpartaAICharacter*>(c.pvpTarget) : nullptr;
                    if (target)
                    {
                        FVector a = target->K2_GetActorLocation(), b = c.pawn->K2_GetActorLocation();
                        targetDistance = sqrt((a.X - b.X) * (a.X - b.X) + (a.Y - b.Y) * (a.Y - b.Y));
                    }
                }
                else
                    target = NearestHostileEnemy(c.pawn, targetDistance);
                targetIndex = target ? target->Index : -1;
            }
            if (target && !IsAlive(target, targetIndex)) target = nullptr;
            if (!FarScenario() && (!target || targetDistance > GuestFarDistance) && c.now - lastTeleport >= GuestTeleportEvery)
            {
                lastTeleport = c.now;
                Log("автотест: гость — врага рядом нет (%s), прошу перенос к хосту", target ? "далеко" : "не найден");
                c.command("ms2 tohost");
            }
            if (target)
            {
                FVector to = target->K2_GetActorLocation();
                double dx = to.X - own.X, dy = to.Y - own.Y;
                double distance = sqrt(dx * dx + dy * dy);
                targetDistance = distance;
                if (distance > 1.0 && distance <= farDistance)
                {
                    FVector direction{ dx / distance, dy / distance, 0.0 };
                    FRotator facing{ 0.0, atan2(dy, dx) * 180.0 / 3.14159265358979, 0.0 };
                    if (c.pawn->Controller) c.pawn->Controller->SetControlRotation(facing);
                    if (distance > AttackDistance)
                    {
                        MoveAvoiding(c, own, direction);
                    }
                    else if (static const bool shootScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=shoot") != nullptr; shootScenario)
                    {
                        // Сценарий shoot: вместо ударов выстрелы из оружия дальнего боя: прицелиться, подержать, выстрелить
                        // Как игрок: зажать Ctrl (оружие достаётся), ЛКМ, дождаться выстрела и только потом отпустить:
                        // иначе убирание оружия обрывает монтаж выстрела раньше, чем снаряд создан
                        static double aimStart = 0;
                        static bool fired = false;
                        if (aimStart == 0)
                        {
                            if (c.now - lastAttack >= AttackEvery)
                            {
                                c.pawn->K2_SetActorRotation(facing, false);
                                if (!InjectPress(c.pawn, AimPressAction)) Log("автотест: прицел не отправлен");
                                aimStart = c.now;
                                fired = false;
                            }
                        }
                        else if (c.now - aimStart < AimDrawTime + AimAfterShot)
                        {
                            InjectPress(c.pawn, AimHoldAction);
                            if (!fired && c.now - aimStart >= AimDrawTime)
                            {
                                fired = true;
                                attacks++;
                                if (!InjectPress(c.pawn, SidearmPressAction) && attacks <= 3) Log("автотест: выстрел не отправлен");
                                InjectPress(c.pawn, SidearmReleaseAction);
                            }
                        }
                        else
                        {
                            InjectPress(c.pawn, AimReleaseAction);
                            aimStart = 0;
                            lastAttack = c.now;
                        }
                    }
                    else if (c.now - lastAttack >= AttackEvery && !c.pvpLocked)
                    {
                        lastAttack = c.now;
                        c.pawn->K2_SetActorRotation(facing, false);
                        attacks++;
                        // Сценарий dodge: вместо ударов рывки, проверка отмены удара, пришедшего после рывка
                        static const bool dodgeScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=dodge") != nullptr;
                        if (!InjectPress(c.pawn, dodgeScenario ? DodgeAction : AttackAction) && attacks <= 3) Log("автотест: нажатие не отправлено");
                    }
                }
            }
            if (c.now - lastProgress >= ProgressEvery)
            {
                lastProgress = c.now;
                FVector v = c.pawn->GetVelocity();
                Log("автотест: гость — цель %s, до неё %.1f м, скорость %.0f, пройдено %.1f м, ударов %d",
                    target ? target->Class->GetName().c_str() : "нет", target ? targetDistance / 100.0 : -1.0, sqrt(v.X * v.X + v.Y * v.Y),
                    walked / 100.0, attacks);
            }
            if (c.now - fightStart >= Duration()) Finish(c.now);
        }
    }

    AutoRole AutoTestRole()
    {
        static const AutoRole role = [] {
            const wchar_t* line = GetCommandLineW();
            if (wcsstr(line, L"-ms2auto=host")) return AutoRole::Host;
            if (wcsstr(line, L"-ms2auto=guest")) return AutoRole::Guest;
            return AutoRole::None;
        }();
        return role;
    }

    void AutoTestTick(const AutoContext& c)
    {
        AutoRole role = AutoTestRole();
        switch (phase)
        {
        case Phase::WaitMenu:
            if (c.now - lastMenuSearch < 1.0) return;
            lastMenuSearch = c.now;
            if (!FindMainMenu()) return;
            Log("автотест: главное меню найдено, роль %s", role == AutoRole::Host ? "хост" : "гость");
            SetPhase(Phase::Settle, c.now);
            return;
        case Phase::Settle:
        {
            if (c.now - phaseStart < MenuSettle) return;
            UObject* menu = FindMainMenu();
            if (!menu) return;
            c.command(role == AutoRole::Host ? "ms2 host" : "ms2 join");
            // -ms2slot=N — другой слот сохранения (другой персонаж и скин), иначе «Продолжить»
            if (const wchar_t* slot = wcsstr(GetCommandLineW(), L"-ms2slot="))
            {
                Log("автотест: загрузка слота %d", _wtoi(slot + 9));
                LoadSlotFromMainMenu(menu, _wtoi(slot + 9));
            }
            else
            {
                Log("автотест: «Продолжить»");
                ContinueFromMainMenu(menu);
            }
            SetPhase(Phase::WaitWorld, c.now);
            return;
        }
        case Phase::WaitWorld:
            if (!c.pawn || !InGameWorld()) return;
            Log("автотест: в мире (загрузка %.0f с)", c.now - phaseStart);
            SetPhase(Phase::WaitGuest, c.now);
            return;
        case Phase::WaitGuest:
            if (!c.pawn || !c.sessionActive || c.players < 2) return;
            Log("автотест: игроков в сессии %zu", c.players);
            SetPhase(Phase::Fight, c.now);
            fightStart = c.now;
            lastTeleport = c.now;  // первый перенос гость делает сам
            return;
        case Phase::Fight:
            if (!c.pawn) return;
            // leave — тоже неуязвимы: гость должен дожить до новых врагов (догоняющий монтаж) и выхода из сессии
            static const bool leaveScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=leave") != nullptr;
            static const bool hostLeaveScenario = wcsstr(GetCommandLineW(), L"-ms2scenario=hostleave") != nullptr;
            if (AggroScenario() || FarScenario() || leaveScenario || hostLeaveScenario) KeepAlive(c.pawn);
            // hostleave: хост выходит из сессии посреди боя — гость должен вернуться к своему костру (сброс мира)
            if (hostLeaveScenario && role == AutoRole::Host && !hostLeft && c.now - fightStart >= LeaveAfter)
            {
                hostLeft = true;
                Log("автотест: хост выходит из сессии (сценарий hostleave)");
                c.command("ms2 leave");
            }
            // -ms2testcloth: гость надевает одежду и маску; у хоста они должны появиться на фантоме (лог «фантом: надеваю»)
            if (!clothTested && role == AutoRole::Guest && c.now - fightStart >= SkinTestAt && wcsstr(GetCommandLineW(), L"-ms2testcloth"))
            {
                clothTested = true;
                ApplyTestClothing(c.pawn);
            }
            // -ms2testskin: гость надевает скин; у хоста материалы фантома должны смениться (лог «фантом: материал»)
            if (!skinTested && role == AutoRole::Guest && c.now - fightStart >= SkinTestAt && wcsstr(GetCommandLineW(), L"-ms2testskin"))
            {
                skinTested = true;
                ApplyTestSkin(c.pawn);
            }
            if (role == AutoRole::Host)
            {
                if (!FarScenario() && !PvpScenario()) HostTick(c);
                if (AggroScenario()) HostAggroPhases(c);
                if (c.now - fightStart >= Duration() + 30.0) Finish(c.now);  // конец теста решает гость, это запас
            }
            else if (AggroScenario())
            {
                // Гость стоит рядом с хостом и ничего не делает
                if (!guestMoved && c.now - fightStart >= GuestToHostAt)
                {
                    guestMoved = true;
                    c.command("ms2 tohost");
                }
                if (c.now - fightStart >= Duration()) Finish(c.now);
            }
            else
            {
                GuestTick(c);
            }
            return;
        case Phase::Done:
            return;
        }
    }
}
