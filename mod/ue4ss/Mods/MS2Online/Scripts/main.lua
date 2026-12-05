-- MS2Online: сетевой мод для Mortal Shell 2. Lua-часть — только вход в игру; вся сетевая логика в
-- native\MS2OnlineNative.dll (своя сеть в духе Souls: каждый игрок в своём мире, хост — авторитет).
-- 1) Оживляет скрытую кнопку «CO-OP (EXPERIMENTAL)» в главном меню. Игра показывает её, только если существует
--    класс плагина /MS2CoopLab/UI/BP_CoopMenuActions (его нет в релизе):
--    WBP_MGT_MainScreen.HandleButtonVisibility → BPFL_CoopMenu.IsCoopAvailable → SetVisibility(WBP_NBMM_Coop).
-- 2) Кнопки кооп-меню передают DLL команды «ms2 host» / «ms2 join»: DLL перехватывает
--    KismetSystemLibrary:ExecuteConsoleCommand с префиксом «ms2» в хуке ProcessEvent, до движка они не доходят.
--    Затем сразу открывается меню загрузки сохранений.
-- 3) Грузит DLL в игровом потоке — DLL запоминает его как игровой.
-- Горячие клавиши (в DLL, только окну в фокусе): Ctrl+F5 хост, Ctrl+F6 подключиться, Ctrl+F7 выйти, Ctrl+F8 статус.

local MainScreenClass = "/Game/Sparta/UI/MainMenu/WBP_MGT_MainScreen.WBP_MGT_MainScreen_C"
local CoopMenuClass = "/Game/Sparta/UI/CoOp/WBP_CoopMenu.WBP_CoopMenu_C"

local ESlateVisibility_Visible = 0

-- Индексы кнопок в WBP_CoopMenu.HandleConfirmation
local ButtonHost = 0
local ButtonJoin = 1

local function Log(text)
    print("[MS2Online] " .. text .. "\n")
end

-- Команда для DLL (перехватывается в ProcessEvent)
local function NativeCommand(worldContext, command)
    StaticFindObject("/Script/Engine.Default__KismetSystemLibrary"):ExecuteConsoleCommand(worldContext, command, nil)
end

-- Показать кнопку кооператива и перестроить навигацию меню
local function ShowCoopButton(screen)
    if not screen or not screen:IsValid() then return end
    local button = screen.WBP_NBMM_Coop
    if not button or not button:IsValid() then return end
    button:SetVisibility(ESlateVisibility_Visible)
    screen:RefreshNavigation()
    Log("кнопка CO-OP включена")
end

-- Хуки на блупринты можно ставить только после загрузки их класса, поэтому ставим при создании первого объекта
local hooked = {}

local function HookOnce(key, path, callback)
    if hooked[key] then return end
    local ok, err = pcall(RegisterHook, path, callback)
    if ok then
        hooked[key] = true
        Log("хук: " .. path)
    else
        Log("не удалось поставить хук " .. path .. ": " .. tostring(err))
    end
end

-- Главный экран меню (для открытия загрузки сохранений после кнопок кооп-меню)
local mainScreen = nil

local function HookMainScreen()
    -- После родной HandleButtonVisibility (она прячет кнопку) включаем её обратно
    HookOnce("visibility", MainScreenClass .. ":HandleButtonVisibility", function(self)
        mainScreen = self:get()
        ShowCoopButton(mainScreen)
        -- Главный экран снова виден (например, «Назад» из выбора сохранения): незаконченный вход гостя DLL сбросит,
        -- иначе следующий Join упирался в «уже подключаюсь» (тест 13.11)
        if mainScreen and mainScreen:IsValid() then NativeCommand(mainScreen, "ms2 mainmenu") end
    end)
end

-- Меню загрузки сохранений — как кнопка «Загрузить игру»: WBP_MGT_MainScreen.HandleConfirmation(WBP_NBMM_Load)
-- рассылает OpenLoadGameMenu. Хост выбирает мир, гость — своего персонажа (после загрузки его перенесёт к хосту)
local function OpenLoadGameMenu()
    local screen = mainScreen
    if not screen or not screen:IsValid() then
        screen = FindFirstOf("WBP_MGT_MainScreen_C")  -- разово, по нажатию
    end
    if not screen or not screen:IsValid() then
        Log("меню загрузки: главный экран не найден")
        return
    end
    screen:HandleConfirmation(screen.WBP_NBMM_Load)
    Log("меню загрузки сохранений открыто")
end

NotifyOnNewObject(MainScreenClass, HookMainScreen)

-- Если главное меню уже создано до загрузки мода — ставим хук и включаем кнопку сразу
ExecuteInGameThread(function()
    local screen = FindFirstOf("WBP_MGT_MainScreen_C")
    if screen and screen:IsValid() then
        HookMainScreen()
        ShowCoopButton(screen)
    end
end)

NotifyOnNewObject(CoopMenuClass, function()
    HookOnce("confirm", CoopMenuClass .. ":HandleConfirmation", function(self, widget, index)
        local menu = self:get()
        local i = index:get()
        -- То же окно в мире — меню F2 из DLL со своими пунктами (DLL обрабатывает их сама): здесь только главное меню
        local screen = FindFirstOf("WBP_MGT_MainScreen_C")  -- разово, по нажатию
        if not screen or not screen:IsValid() then return end
        local command = (i == ButtonHost and "ms2 host") or (i == ButtonJoin and "ms2 join") or nil
        if not command then return end
        ExecuteInGameThread(function()
            NativeCommand(menu, command)
            -- Закрыть кооп-меню, как кнопка «Назад» (она вызывает OnMenuClose), и сразу открыть выбор сохранения.
            -- Пауза — чтобы главный экран успел вернуться после закрытия кооп-меню
            if menu:IsValid() then menu:OnMenuClose() end
            ExecuteWithDelay(200, function()
                ExecuteInGameThread(OpenLoadGameMenu)
            end)
        end)
    end)
end)

-- package.loadlib с "*" только загружает DLL (её DllMain ставит хук). Обязательно в игровом потоке.
ExecuteInGameThread(function()
    local ok, err = package.loadlib("ue4ss\\Mods\\MS2Online\\native\\MS2OnlineNative.dll", "*")
    Log(ok and "MS2OnlineNative.dll загружена" or ("MS2OnlineNative.dll не загружена: " .. tostring(err)))
end)
