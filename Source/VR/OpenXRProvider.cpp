#include "VR/OpenXRProvider.h"

#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>

#include <vector>

// LogVR() below uses juce::File/String/FileOutputStream unconditionally, even
// when OpenXR itself is unavailable, so juce_core must not be gated behind
// CE_HAS_OPENXR. juce_opengl.h happens to pull it in transitively, which
// masked this on machines where an OpenXR SDK is present -- it broke as soon
// as CE_HAS_OPENXR was 0 and that include disappeared.
#include <juce_core/juce_core.h>

#if CE_HAS_OPENXR
#include <juce_opengl/juce_opengl.h>
#endif

#if CE_HAS_OPENXR
#ifndef GL_FRAMEBUFFER
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_TEXTURE_2D 0x0DE1
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#endif

#if CE_HAS_OPENXR
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_OPENGL
#include <windows.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

using namespace juce::gl;
#endif

namespace ce::vr {

namespace {

enum InputAction : std::size_t { gripPoseAction, aimPoseAction, thumbstickAction, triggerAction, squeezeAction, primaryAction, menuAction, hapticAction, selectClickAction, gripClickAction, secondaryAction,
    thumbstickClickAction, triggerTouchAction, thumbstickTouchAction, thumbrestTouchAction, primaryTouchAction, secondaryTouchAction };

void LogVR(const std::string& message)
{
    // yyyy-MM-dd HH:mm:ss.SSS, local time -- this file is append-only across
    // every launch (never truncated), so without a timestamp there is no way
    // to tell a fresh attempt's lines apart from an old one's once the text
    // happens to repeat, which it usually does.
    const auto timestamp = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S");
    const auto line = "[" + timestamp + "] [vr] " + juce::String(message);
    std::cerr << line << std::endl;
#if CE_STANDALONE_RUNTIME
    juce::Logger::writeToLog(line);
    return;
#endif
    // Diagnostics belong with the launched Engine binary, never in a
    // machine-specific user directory. The shared debug executable therefore
    // writes under its configured D: location, while an installed build keeps
    // its diagnostics with its own installation.
    const auto logDirectory = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                                  .getParentDirectory().getChildFile("logs");
    if (!logDirectory.createDirectory()) return;
    const auto logFile = logDirectory.getChildFile("openxr-diagnostics.log");
    if (auto stream = std::unique_ptr<juce::FileOutputStream>(logFile.createOutputStream(true)))
        stream->writeText(line + "\n", false, false, "UTF-8");
}

#if CE_HAS_OPENXR
void LogXrResult(XrInstance instance, const char* operation, XrResult result)
{
    char resultText[XR_MAX_RESULT_STRING_SIZE]{};
    if (instance != XR_NULL_HANDLE)
        xrResultToString(instance, result, resultText);
    LogVR(std::string(operation) + " -> " + (resultText[0] != '\0' ? resultText : std::to_string(result)));
}
#endif

} // namespace

OpenXRProvider::~OpenXRProvider()
{
    shutdown();
}

bool OpenXRProvider::initialize()
{
    shutdown();
    runtimeName_.clear();
    diagnostic_.clear();
#if CE_HAS_OPENXR
    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    createInfo.applicationInfo.apiVersion = XR_MAKE_VERSION(1,0,0);
    std::snprintf(createInfo.applicationInfo.applicationName, XR_MAX_APPLICATION_NAME_SIZE, "Djehuti Engine");
    std::snprintf(createInfo.applicationInfo.engineName, XR_MAX_ENGINE_NAME_SIZE, "Djehuti Engine");
    const char* extensions[] = { XR_KHR_OPENGL_ENABLE_EXTENSION_NAME };
    createInfo.enabledExtensionCount = 1;
    createInfo.enabledExtensionNames = extensions;
    XrInstance instance = XR_NULL_HANDLE;
    LogVR("xrCreateInstance: requesting apiVersion=" + std::to_string(createInfo.applicationInfo.apiVersion) +
          ", extensions=[" + XR_KHR_OPENGL_ENABLE_EXTENSION_NAME + "]");
    const auto createResult = xrCreateInstance(&createInfo, &instance);
    if (createResult != XR_SUCCESS) {
        LogXrResult(XR_NULL_HANDLE, "xrCreateInstance", createResult);
        diagnostic_ = "OpenXR initialization failed (" + (createResult==XR_ERROR_RUNTIME_UNAVAILABLE
            ? std::string("XR_ERROR_RUNTIME_UNAVAILABLE") : std::to_string(createResult))
            + "). Select an OpenXR runtime with OpenGL support.";
        return false;
    }
    XrInstanceProperties instanceProps{XR_TYPE_INSTANCE_PROPERTIES};
    if (xrGetInstanceProperties(instance, &instanceProps) == XR_SUCCESS) {
        runtimeName_ = instanceProps.runtimeName;
        LogVR(std::string("xrCreateInstance succeeded -- runtime: ") + instanceProps.runtimeName +
              " " + std::to_string(XR_VERSION_MAJOR(instanceProps.runtimeVersion)) + "." +
              std::to_string(XR_VERSION_MINOR(instanceProps.runtimeVersion)) + "." +
              std::to_string(XR_VERSION_PATCH(instanceProps.runtimeVersion)));
    }
    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XrSystemId system = XR_NULL_SYSTEM_ID;
    const auto systemResult = xrGetSystem(instance, &systemInfo, &system);
    if (systemResult != XR_SUCCESS) {
        LogXrResult(instance, "xrGetSystem", systemResult);
        diagnostic_ = "OpenXR headset discovery failed (" + (systemResult==XR_ERROR_FORM_FACTOR_UNAVAILABLE
            ? std::string("XR_ERROR_FORM_FACTOR_UNAVAILABLE") : std::to_string(systemResult))
            + "). Connect the headset and start its Link or OpenXR session.";
        xrDestroyInstance(instance);
        return false;
    }
    instance_ = reinterpret_cast<void*>(instance);
    system_ = reinterpret_cast<void*>(static_cast<std::uintptr_t>(system));
    state_ = engine::vr::SessionState::ready;
    LogVR("OpenXR instance and HMD system discovered.");
    return true;
#else
    diagnostic_ = "This build has no OpenXR loader.";
    return false;
#endif
}

bool OpenXRProvider::initializeOpenGL(void* rawOpenGLContext, bool seated)
{
#if CE_HAS_OPENXR
    if (instance_ == nullptr || system_ == nullptr || rawOpenGLContext == nullptr || session_ != nullptr)
        return false;

    const auto fail = [&](const char* reason) {
        diagnostic_ = reason;
        LogVR(diagnostic_);
        shutdown();
        return false;
    };
    auto instance = reinterpret_cast<XrInstance>(instance_);
    const auto system = static_cast<XrSystemId>(reinterpret_cast<std::uintptr_t>(system_));
    XrGraphicsRequirementsOpenGLKHR requirements{ XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_KHR };
    PFN_xrGetOpenGLGraphicsRequirementsKHR getRequirements = nullptr;
    if (xrGetInstanceProcAddr(instance, "xrGetOpenGLGraphicsRequirementsKHR",
                              reinterpret_cast<PFN_xrVoidFunction*>(&getRequirements)) != XR_SUCCESS
        || !getRequirements || XR_FAILED(getRequirements(instance, system, &requirements)))
        return fail("OpenXR OpenGL requirements are unavailable.");
    GLint major{}, minor{};
    glGetIntegerv(GL_MAJOR_VERSION,&major);
    glGetIntegerv(GL_MINOR_VERSION,&minor);
    const auto version = XR_MAKE_VERSION(major,minor,0);
    if (version<requirements.minApiVersionSupported || version>requirements.maxApiVersionSupported)
        return fail("The current OpenGL context is outside the runtime's supported version range.");

    XrGraphicsBindingOpenGLWin32KHR binding{ XR_TYPE_GRAPHICS_BINDING_OPENGL_WIN32_KHR };
    binding.hDC = wglGetCurrentDC();
    binding.hGLRC = reinterpret_cast<HGLRC>(rawOpenGLContext);
    if (!binding.hDC || binding.hGLRC != wglGetCurrentContext())
        return fail("OpenXR requires the current Windows OpenGL drawable.");
    XrSessionCreateInfo sessionInfo{ XR_TYPE_SESSION_CREATE_INFO };
    sessionInfo.next = &binding;
    sessionInfo.systemId = system;
    XrSession session = XR_NULL_HANDLE;
    const auto sessionResult = xrCreateSession(instance, &sessionInfo, &session);
    if (XR_FAILED(sessionResult)) {
        LogXrResult(instance, "xrCreateSession", sessionResult);
        return fail("The OpenXR runtime rejected the graphics session. Check the active GPU and runtime.");
    }
    session_ = reinterpret_cast<void*>(session);
    const auto createSpace = [&](XrReferenceSpaceType type, void*& slot) {
        XrReferenceSpaceCreateInfo info{ XR_TYPE_REFERENCE_SPACE_CREATE_INFO };
        info.referenceSpaceType = type;
        info.poseInReferenceSpace.orientation.w = 1;
        XrSpace space = XR_NULL_HANDLE;
        if (XR_FAILED(xrCreateReferenceSpace(session,&info,&space))) return false;
        slot = reinterpret_cast<void*>(space);
        return true;
    };
    stage_ = !seated && createSpace(XR_REFERENCE_SPACE_TYPE_STAGE,space_);
    if (!stage_ && !createSpace(XR_REFERENCE_SPACE_TYPE_LOCAL,space_))
        return fail("The OpenXR runtime did not provide a usable stage or local reference space.");
    referenceSpace_ = stage_ ? "stage" : "local";
    if (!createSpace(XR_REFERENCE_SPACE_TYPE_VIEW,viewSpace_))
        return fail("The OpenXR runtime did not provide a headset view space.");
    std::array<XrViewConfigurationView,2> configs{
        XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW},XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW}};
    std::uint32_t viewCount{};
    if (XR_FAILED(xrEnumerateViewConfigurationViews(instance,system,XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO,
        static_cast<std::uint32_t>(configs.size()),&viewCount,configs.data())) || viewCount!=2)
        return fail("The OpenXR runtime did not provide a two-eye view configuration.");
    std::uint32_t formatCount{};
    if (XR_FAILED(xrEnumerateSwapchainFormats(session,0,&formatCount,nullptr)) || formatCount==0)
        return fail("The OpenXR runtime did not offer a color swapchain format.");
    std::vector<std::int64_t> formats(formatCount);
    if (XR_FAILED(xrEnumerateSwapchainFormats(session,formatCount,&formatCount,formats.data())))
        return fail("The OpenXR runtime could not enumerate color swapchain formats.");
    const auto selected=std::find_if(formats.begin(),formats.end(),[](auto type){
        return type==GL_SRGB8_ALPHA8 || type==GL_RGBA8;
    });
    if (selected==formats.end()) return fail("The OpenXR runtime lacks an RGBA8 OpenGL swapchain format.");

    for (int eye=0;eye<2;++eye) {
        auto& size=eyeSize_[eye];
        size={configs[eye].recommendedImageRectWidth,configs[eye].recommendedImageRectHeight};
        XrSwapchainCreateInfo info{ XR_TYPE_SWAPCHAIN_CREATE_INFO };
        info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_SRC_BIT;
        info.format = *selected;
        info.sampleCount = 1;
        info.width = size.width;
        info.height = size.height;
        info.faceCount = info.arraySize = info.mipCount = 1;
        XrSwapchain swapchain = XR_NULL_HANDLE;
        if (XR_FAILED(xrCreateSwapchain(session,&info,&swapchain)))
            return fail("The OpenXR runtime could not allocate the eye swapchain.");
        swapchains_[eye]=static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(swapchain));
        std::uint32_t count{};
        if (XR_FAILED(xrEnumerateSwapchainImages(swapchain,0,&count,nullptr)) || count==0)
            return fail("The OpenXR eye swapchain contains no images.");
        std::vector<XrSwapchainImageOpenGLKHR> images(count,XrSwapchainImageOpenGLKHR{XR_TYPE_SWAPCHAIN_IMAGE_OPENGL_KHR});
        if (XR_FAILED(xrEnumerateSwapchainImages(swapchain,count,&count,reinterpret_cast<XrSwapchainImageBaseHeader*>(images.data()))))
            return fail("The OpenXR eye images could not be enumerated.");
        for (const auto& image : images) swapchainImages_[eye].push_back(image.image);
        glGenFramebuffers(1,&framebuffers_[eye]);
        glGenRenderbuffers(1,&depth_[eye]);
        glBindRenderbuffer(GL_RENDERBUFFER,depth_[eye]);
        glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,static_cast<GLsizei>(size.width),static_cast<GLsizei>(size.height));
        glBindRenderbuffer(GL_RENDERBUFFER,0);
        glBindFramebuffer(GL_FRAMEBUFFER,framebuffers_[eye]);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,depth_[eye]);
        glBindFramebuffer(GL_FRAMEBUFFER,0);
    }
    renderSize_=eyeSize_[0];
    if (!initializeInput()) return fail("OpenXR action or controller setup failed.");
    state_ = engine::vr::SessionState::ready;
    LogVR("OpenXR graphics session initialized successfully.");
    return true;
#else
    (void)rawOpenGLContext;
    (void)seated;
    return false;
#endif
}

void OpenXRProvider::shutdown()
{
#if CE_HAS_OPENXR
    if (frameBegun_) endFrameWithoutLayers();
    for (auto& aimSpace : aimSpaces_)
        if (aimSpace) xrDestroySpace(reinterpret_cast<XrSpace>(aimSpace));
    for (auto& gripSpace : gripSpaces_)
        if (gripSpace) xrDestroySpace(reinterpret_cast<XrSpace>(gripSpace));
    if (viewSpace_) xrDestroySpace(reinterpret_cast<XrSpace>(viewSpace_));
    for (int eye=0;eye<2;++eye) {
        if (framebuffers_[eye]) glDeleteFramebuffers(1,&framebuffers_[eye]);
        if (depth_[eye]) glDeleteRenderbuffers(1,&depth_[eye]);
    }
    if (actionSet_ != nullptr) xrDestroyActionSet(reinterpret_cast<XrActionSet>(actionSet_));
    if (space_ != nullptr) xrDestroySpace(reinterpret_cast<XrSpace>(space_));
    if (session_ != nullptr) {
        auto session = reinterpret_cast<XrSession>(session_);
        for (const auto swapchain : swapchains_) {
            if (swapchain != 0) xrDestroySwapchain(reinterpret_cast<XrSwapchain>(static_cast<std::uintptr_t>(swapchain)));
        }
        xrDestroySession(session);
    }
    if (instance_ != nullptr) xrDestroyInstance(reinterpret_cast<XrInstance>(instance_));
#endif
    instance_ = nullptr;
    system_ = nullptr;
    session_ = nullptr;
    space_ = nullptr;
    swapchains_ = {};
    swapchainImages_ = {};
    acquiredImages_ = {};
    framebuffers_ = {};
    imageAcquired_ = {};
    actionSet_ = nullptr;
    actions_ = {};
    aimSpaces_ = {};
    gripSpaces_ = {};
    depth_ = {};
    viewSpace_ = nullptr;
    stage_ = false;
    referenceSpace_.clear();
    spaceChangeTime_ = 0;
    spaceGeneration_ = 0;
    frameBegun_ = false;
    displayTime_ = 0;
    state_ = engine::vr::SessionState::unavailable;
}

bool OpenXRProvider::initializeInput()
{
#if CE_HAS_OPENXR
    const auto instance = reinterpret_cast<XrInstance>(instance_);
    const auto session = reinterpret_cast<XrSession>(session_);
    XrActionSetCreateInfo actionSetInfo{ XR_TYPE_ACTION_SET_CREATE_INFO };
    std::snprintf(actionSetInfo.actionSetName, XR_MAX_ACTION_SET_NAME_SIZE, "%s", "creation_engine_editor");
    std::snprintf(actionSetInfo.localizedActionSetName, XR_MAX_LOCALIZED_ACTION_SET_NAME_SIZE, "%s", "Djehuti Engine Editor");
    XrActionSet actionSet = XR_NULL_HANDLE;
    if (xrCreateActionSet(instance, &actionSetInfo, &actionSet) != XR_SUCCESS) return false;
    actionSet_ = reinterpret_cast<void*>(actionSet);

    std::array<XrPath, 2> hands{};
    if (xrStringToPath(instance, "/user/hand/left", &hands[0]) != XR_SUCCESS ||
        xrStringToPath(instance, "/user/hand/right", &hands[1]) != XR_SUCCESS) return false;
    const auto createAction = [&](InputAction index, const char* name, const char* label, XrActionType type) {
        XrActionCreateInfo info{ XR_TYPE_ACTION_CREATE_INFO };
        std::snprintf(info.actionName, XR_MAX_ACTION_NAME_SIZE, "%s", name);
        std::snprintf(info.localizedActionName, XR_MAX_LOCALIZED_ACTION_NAME_SIZE, "%s", label);
        info.actionType = type;
        info.countSubactionPaths = static_cast<std::uint32_t>(hands.size());
        info.subactionPaths = hands.data();
        XrAction action = XR_NULL_HANDLE;
        if (xrCreateAction(actionSet, &info, &action) != XR_SUCCESS) return false;
        actions_[index] = reinterpret_cast<void*>(action);
        return true;
    };
    if (!createAction(gripPoseAction, "grip_pose", "Grip Pose", XR_ACTION_TYPE_POSE_INPUT) ||
        !createAction(aimPoseAction, "aim_pose", "Aim Pose", XR_ACTION_TYPE_POSE_INPUT) ||
        !createAction(thumbstickAction, "thumbstick", "Thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT) ||
        !createAction(triggerAction, "trigger", "Trigger", XR_ACTION_TYPE_FLOAT_INPUT) ||
        !createAction(squeezeAction, "squeeze", "Squeeze", XR_ACTION_TYPE_FLOAT_INPUT) ||
        !createAction(primaryAction, "primary", "Primary Button", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(menuAction, "menu", "Menu Button", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(hapticAction, "haptic", "Haptic Feedback", XR_ACTION_TYPE_VIBRATION_OUTPUT) ||
        !createAction(selectClickAction, "select_button", "Select Button", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(gripClickAction, "grip_button", "Grip Button", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(secondaryAction, "secondary", "Secondary Button", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(thumbstickClickAction, "thumbstick_click", "Thumbstick Click", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(triggerTouchAction, "trigger_touch", "Trigger Touch", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(thumbstickTouchAction, "thumbstick_touch", "Thumbstick Touch", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(thumbrestTouchAction, "thumbrest_touch", "Thumbrest Touch", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(primaryTouchAction, "primary_touch", "Primary Button Touch", XR_ACTION_TYPE_BOOLEAN_INPUT) ||
        !createAction(secondaryTouchAction, "secondary_touch", "Secondary Button Touch", XR_ACTION_TYPE_BOOLEAN_INPUT)) return false;

    const auto path = [&](const char* value) { XrPath result = XR_NULL_PATH; xrStringToPath(instance, value, &result); return result; };
    using Binding=std::pair<InputAction,const char*>;
    const auto suggest=[&](const char* profile,std::initializer_list<Binding> controls) {
        std::vector<XrActionSuggestedBinding> bindings;
        const auto add=[&](InputAction action,const char* control) {
            const auto controlPath=path(control);
            if (controlPath!=XR_NULL_PATH) bindings.push_back({reinterpret_cast<XrAction>(actions_[action]),controlPath});
        };
        for (const auto& [action,control] : std::array<Binding,6>{{
            {gripPoseAction,"/user/hand/left/input/grip/pose"}, {gripPoseAction,"/user/hand/right/input/grip/pose"},
            {aimPoseAction,"/user/hand/left/input/aim/pose"}, {aimPoseAction,"/user/hand/right/input/aim/pose"},
            {hapticAction,"/user/hand/left/output/haptic"}, {hapticAction,"/user/hand/right/output/haptic"}
        }}) add(action,control);
        for (const auto& [action,control] : controls) add(action,control);
        XrInteractionProfileSuggestedBinding suggestion{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggestion.interactionProfile=path(profile);
        suggestion.countSuggestedBindings=static_cast<std::uint32_t>(bindings.size());
        suggestion.suggestedBindings=bindings.data();
        const auto result=xrSuggestInteractionProfileBindings(instance,&suggestion);
        if (XR_FAILED(result)) LogXrResult(instance,profile,result);
        return XR_SUCCEEDED(result);
    };
    bool recognized=suggest("/interaction_profiles/khr/simple_controller",{
        {selectClickAction,"/user/hand/left/input/select/click"},{selectClickAction,"/user/hand/right/input/select/click"},
        {menuAction,"/user/hand/left/input/menu/click"},{menuAction,"/user/hand/right/input/menu/click"}});
    recognized|=suggest("/interaction_profiles/oculus/touch_controller",{
        {thumbstickAction,"/user/hand/left/input/thumbstick"},{thumbstickAction,"/user/hand/right/input/thumbstick"},
        {triggerAction,"/user/hand/left/input/trigger/value"},{triggerAction,"/user/hand/right/input/trigger/value"},
        {squeezeAction,"/user/hand/left/input/squeeze/value"},{squeezeAction,"/user/hand/right/input/squeeze/value"},
        {primaryAction,"/user/hand/left/input/x/click"},{primaryAction,"/user/hand/right/input/a/click"},
        {secondaryAction,"/user/hand/left/input/y/click"},{secondaryAction,"/user/hand/right/input/b/click"},
        {menuAction,"/user/hand/left/input/menu/click"},
        {thumbstickClickAction,"/user/hand/left/input/thumbstick/click"},{thumbstickClickAction,"/user/hand/right/input/thumbstick/click"},
        {triggerTouchAction,"/user/hand/left/input/trigger/touch"},{triggerTouchAction,"/user/hand/right/input/trigger/touch"},
        {thumbstickTouchAction,"/user/hand/left/input/thumbstick/touch"},{thumbstickTouchAction,"/user/hand/right/input/thumbstick/touch"},
        {thumbrestTouchAction,"/user/hand/left/input/thumbrest/touch"},{thumbrestTouchAction,"/user/hand/right/input/thumbrest/touch"},
        {primaryTouchAction,"/user/hand/left/input/x/touch"},{primaryTouchAction,"/user/hand/right/input/a/touch"},
        {secondaryTouchAction,"/user/hand/left/input/y/touch"},{secondaryTouchAction,"/user/hand/right/input/b/touch"}});
    recognized|=suggest("/interaction_profiles/valve/index_controller",{
        {thumbstickAction,"/user/hand/left/input/thumbstick"},{thumbstickAction,"/user/hand/right/input/thumbstick"},
        {triggerAction,"/user/hand/left/input/trigger/value"},{triggerAction,"/user/hand/right/input/trigger/value"},
        {squeezeAction,"/user/hand/left/input/squeeze/value"},{squeezeAction,"/user/hand/right/input/squeeze/value"},
        {primaryAction,"/user/hand/left/input/a/click"},{primaryAction,"/user/hand/right/input/a/click"},
        {secondaryAction,"/user/hand/left/input/b/click"},{secondaryAction,"/user/hand/right/input/b/click"},
        {menuAction,"/user/hand/left/input/b/click"},
        {thumbstickClickAction,"/user/hand/left/input/thumbstick/click"},{thumbstickClickAction,"/user/hand/right/input/thumbstick/click"},
        {triggerTouchAction,"/user/hand/left/input/trigger/touch"},{triggerTouchAction,"/user/hand/right/input/trigger/touch"},
        {thumbstickTouchAction,"/user/hand/left/input/thumbstick/touch"},{thumbstickTouchAction,"/user/hand/right/input/thumbstick/touch"},
        {primaryTouchAction,"/user/hand/left/input/a/touch"},{primaryTouchAction,"/user/hand/right/input/a/touch"},
        {secondaryTouchAction,"/user/hand/left/input/b/touch"},{secondaryTouchAction,"/user/hand/right/input/b/touch"}});
    recognized|=suggest("/interaction_profiles/htc/vive_controller",{
        {thumbstickAction,"/user/hand/left/input/trackpad"},{thumbstickAction,"/user/hand/right/input/trackpad"},
        {triggerAction,"/user/hand/left/input/trigger/value"},{triggerAction,"/user/hand/right/input/trigger/value"},
        {gripClickAction,"/user/hand/left/input/squeeze/click"},{gripClickAction,"/user/hand/right/input/squeeze/click"},
        {primaryAction,"/user/hand/left/input/trackpad/click"},{primaryAction,"/user/hand/right/input/trackpad/click"},
        {menuAction,"/user/hand/left/input/menu/click"},{menuAction,"/user/hand/right/input/menu/click"}});
    if (!recognized) return false;
    for (std::size_t hand=0;hand<hands.size();++hand) {
        const auto createSpace=[&](InputAction action,void*& slot) {
            XrActionSpaceCreateInfo info{XR_TYPE_ACTION_SPACE_CREATE_INFO};
            info.action=reinterpret_cast<XrAction>(actions_[action]);
            info.subactionPath=hands[hand];
            info.poseInActionSpace.orientation.w=1;
            XrSpace space=XR_NULL_HANDLE;
            if (XR_FAILED(xrCreateActionSpace(session,&info,&space))) return false;
            slot=reinterpret_cast<void*>(space);
            return true;
        };
        if (!createSpace(aimPoseAction,aimSpaces_[hand]) || !createSpace(gripPoseAction,gripSpaces_[hand])) return false;
    }
    XrSessionActionSetsAttachInfo attach{ XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO };
    attach.countActionSets = 1;
    attach.actionSets = &actionSet;
    return xrAttachSessionActionSets(session, &attach) == XR_SUCCESS;
#else
    return false;
#endif
}

void OpenXRProvider::sampleInput(engine::vr::FrameState& frame)
{
#if CE_HAS_OPENXR
    frame.leftController = {};
    frame.rightController = {};
    if (actionSet_ == nullptr) return;
    const auto instance = reinterpret_cast<XrInstance>(instance_);
    const auto session = reinterpret_cast<XrSession>(session_);
    std::array<XrPath, 2> hands{};
    xrStringToPath(instance, "/user/hand/left", &hands[0]);
    xrStringToPath(instance, "/user/hand/right", &hands[1]);
    const XrActiveActionSet activeSet{ reinterpret_cast<XrActionSet>(actionSet_), XR_NULL_PATH };
    XrActionsSyncInfo syncInfo{ XR_TYPE_ACTIONS_SYNC_INFO };
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeSet;
    if (xrSyncActions(session, &syncInfo) != XR_SUCCESS) return;
    // An action that is inactive (focus lost, profile switch) is not a release: report whether it was active so the caller can
    // hold the previous value instead.
    const auto getFloat = [&](InputAction action, XrPath hand, bool& active) {
        XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO }; info.action = reinterpret_cast<XrAction>(actions_[action]); info.subactionPath = hand;
        XrActionStateFloat state{ XR_TYPE_ACTION_STATE_FLOAT }; xrGetActionStateFloat(session, &info, &state);
        active = state.isActive == XR_TRUE;
        return active ? state.currentState : 0.0f;
    };
    const auto getBoolean = [&](InputAction action, XrPath hand, bool& active) {
        XrActionStateGetInfo info{ XR_TYPE_ACTION_STATE_GET_INFO }; info.action = reinterpret_cast<XrAction>(actions_[action]); info.subactionPath = hand;
        XrActionStateBoolean state{ XR_TYPE_ACTION_STATE_BOOLEAN }; xrGetActionStateBoolean(session, &info, &state);
        active = state.isActive == XR_TRUE;
        return active && state.currentState == XR_TRUE;
    };
    const auto currentProfile=[&](XrPath hand) {
        using Profile=engine::vr::ControllerState::Profile;
        XrInteractionProfileState state{XR_TYPE_INTERACTION_PROFILE_STATE};
        if (XR_FAILED(xrGetCurrentInteractionProfile(session,hand,&state)) || state.interactionProfile==XR_NULL_PATH) return Profile::unknown;
        char buffer[XR_MAX_PATH_LENGTH]{};
        std::uint32_t length=0;
        if (XR_FAILED(xrPathToString(instance,state.interactionProfile,sizeof buffer,&length,buffer))) return Profile::unknown;
        const std::string_view name(buffer);
        if (name=="/interaction_profiles/oculus/touch_controller") return Profile::touch;
        if (name=="/interaction_profiles/valve/index_controller") return Profile::index;
        if (name=="/interaction_profiles/htc/vive_controller") return Profile::vive;
        if (name=="/interaction_profiles/khr/simple_controller") return Profile::simple;
        return Profile::unknown;
    };
    for (std::size_t hand = 0; hand < hands.size(); ++hand) {
        auto& controller = hand == 0 ? frame.leftController : frame.rightController;
        auto& memory = inputMemory_[hand];
        XrActionStateGetInfo stickInfo{ XR_TYPE_ACTION_STATE_GET_INFO }; stickInfo.action = reinterpret_cast<XrAction>(actions_[thumbstickAction]); stickInfo.subactionPath = hands[hand];
        XrActionStateVector2f stick{ XR_TYPE_ACTION_STATE_VECTOR2F }; xrGetActionStateVector2f(session, &stickInfo, &stick);
        if (stick.isActive) controller.thumbstick = {stick.currentState.x, stick.currentState.y, 0};
        bool triggerActive=false, squeezeActive=false, selectActive=false, gripActive=false, primaryActive=false, secondaryActive=false, menuActive=false;
        controller.trigger=getFloat(triggerAction,hands[hand],triggerActive);
        controller.squeeze=getFloat(squeezeAction,hands[hand],squeezeActive);
        const bool selectClick=getBoolean(selectClickAction,hands[hand],selectActive);
        const bool gripClick=getBoolean(gripClickAction,hands[hand],gripActive);
        const bool primary=getBoolean(primaryAction,hands[hand],primaryActive);
        const bool secondary=getBoolean(secondaryAction,hands[hand],secondaryActive);
        const bool menu=getBoolean(menuAction,hands[hand],menuActive);
        // Click and touch inputs only matter while active; an inactive one reads false (it is not a gameplay release).
        bool unused=false;
        controller.thumbstickPressed=getBoolean(thumbstickClickAction,hands[hand],unused);
        controller.triggerTouched=getBoolean(triggerTouchAction,hands[hand],unused);
        controller.thumbstickTouched=getBoolean(thumbstickTouchAction,hands[hand],unused);
        controller.thumbrestTouched=getBoolean(thumbrestTouchAction,hands[hand],unused);
        controller.primaryTouched=getBoolean(primaryTouchAction,hands[hand],unused);
        controller.secondaryTouched=getBoolean(secondaryTouchAction,hands[hand],unused);
        controller.profile=currentProfile(hands[hand]);
        const bool anySelect=triggerActive||selectActive, anyGrip=squeezeActive||gripActive;
        // Press at pressThreshold_, release only below releaseThreshold_: a partial pull near one threshold must not chatter
        // and drop a held object.
        const auto analog=[&](float value,bool wasDown) { return value>(wasDown ? releaseThreshold_ : pressThreshold_); };
        // While an input is inactive the last state stands (momentary focus loss is not a genuine release); after
        // kInactiveHold of inactivity the input is released.
        const auto held=[&](bool active,bool now,bool before,std::int64_t& since) {
            if (active) { since=0; return now; }
            if (since==0) since=displayTime_ ? displayTime_ : 1;
            return (displayTime_-since)<kInactiveHoldNs ? before : false;
        };
        controller.selectPressed=held(anySelect,analog(controller.trigger,memory.select)||selectClick,memory.select,memory.selectSince);
        controller.gripPressed=held(anyGrip,analog(controller.squeeze,memory.grip)||gripClick,memory.grip,memory.gripSince);
        controller.primaryPressed=held(primaryActive,primary,memory.primary,memory.primarySince);
        controller.secondaryPressed=held(secondaryActive,secondary,memory.secondary,memory.secondarySince);
        controller.menuPressed=held(menuActive,menu,memory.menu,memory.menuSince);
        memory.select=controller.selectPressed; memory.grip=controller.gripPressed; memory.primary=controller.primaryPressed;
        memory.secondary=controller.secondaryPressed; memory.menu=controller.menuPressed;
        const auto locate=[&](void* source,engine::vr::Pose& pose) {
            XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
            constexpr auto valid=XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            if (!source || XR_FAILED(xrLocateSpace(reinterpret_cast<XrSpace>(source),reinterpret_cast<XrSpace>(space_),
                    displayTime_,&location)) || (location.locationFlags & valid)!=valid) return false;
            pose={{location.pose.position.x,location.pose.position.y,location.pose.position.z},
                {location.pose.orientation.x,location.pose.orientation.y,location.pose.orientation.z,location.pose.orientation.w}};
            return true;
        };
        controller.connected=locate(aimSpaces_[hand],controller.pose);
        // The grip's velocity comes from the runtime's own pose derivative (XrSpaceVelocity) when it is valid.
        XrSpaceVelocity velocity{XR_TYPE_SPACE_VELOCITY};
        XrSpaceLocation gripLocation{XR_TYPE_SPACE_LOCATION, &velocity};
        if (gripSpaces_[hand] && XR_SUCCEEDED(xrLocateSpace(reinterpret_cast<XrSpace>(gripSpaces_[hand]),reinterpret_cast<XrSpace>(space_),
                displayTime_,&gripLocation))) {
            constexpr auto valid=XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
            constexpr auto both=XR_SPACE_VELOCITY_LINEAR_VALID_BIT | XR_SPACE_VELOCITY_ANGULAR_VALID_BIT;
            if ((gripLocation.locationFlags & valid)==valid && (velocity.velocityFlags & both)==both) {
                controller.gripLinearVelocity={velocity.linearVelocity.x,velocity.linearVelocity.y,velocity.linearVelocity.z};
                controller.gripAngularVelocity={velocity.angularVelocity.x,velocity.angularVelocity.y,velocity.angularVelocity.z};
                controller.gripVelocityValid=true;
            }
        }
        controller.gripTracked=locate(gripSpaces_[hand],controller.gripPose);
        if (!controller.connected && controller.gripTracked) {
            controller.connected=true;
            controller.pose=controller.gripPose;
        }
    }
    frame.leftAction = engine::vr::ResolveActions(frame.leftController, frame.leftHand);
    frame.rightAction = engine::vr::ResolveActions(frame.rightController, frame.rightHand);
#else
    (void)frame;
#endif
}

bool OpenXRProvider::pollEvents()
{
#if CE_HAS_OPENXR
    if (instance_ == nullptr || session_ == nullptr)
        return false;
    XrEventDataBuffer event{ XR_TYPE_EVENT_DATA_BUFFER };
    while (xrPollEvent(reinterpret_cast<XrInstance>(instance_), &event) == XR_SUCCESS) {
        if (event.type == XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
            const auto& changed = reinterpret_cast<const XrEventDataSessionStateChanged&>(event);
            const auto session = reinterpret_cast<XrSession>(session_);
            if (changed.state == XR_SESSION_STATE_READY) {
                XrSessionBeginInfo beginInfo{ XR_TYPE_SESSION_BEGIN_INFO };
                beginInfo.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
                const auto beginResult = xrBeginSession(session, &beginInfo);
                LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrBeginSession", beginResult);
                if (beginResult == XR_SUCCESS)
                    state_ = engine::vr::SessionState::running;
            } else if (changed.state == XR_SESSION_STATE_STOPPING) {
                if (frameBegun_) {
                    XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
                    endInfo.displayTime = displayTime_;
                    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
                    xrEndFrame(session, &endInfo);
                    frameBegun_ = false;
                }
                xrEndSession(session);
                state_ = engine::vr::SessionState::stopping;
            } else if (changed.state == XR_SESSION_STATE_EXITING || changed.state == XR_SESSION_STATE_LOSS_PENDING) {
                state_ = engine::vr::SessionState::lost;
                diagnostic_ = "OpenXR session interrupted. The Engine will retry the session.";
            }
        } else if (event.type==XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
            state_=engine::vr::SessionState::lost;
            diagnostic_="OpenXR runtime connection was lost.";
        } else if (event.type==XR_TYPE_EVENT_DATA_REFERENCE_SPACE_CHANGE_PENDING) {
            const auto& change=reinterpret_cast<const XrEventDataReferenceSpaceChangePending&>(event);
            if (change.referenceSpaceType==(stage_ ? XR_REFERENCE_SPACE_TYPE_STAGE : XR_REFERENCE_SPACE_TYPE_LOCAL))
                spaceChangeTime_=change.changeTime;
        }
        event = XrEventDataBuffer{ XR_TYPE_EVENT_DATA_BUFFER };
    }
    return state_ == engine::vr::SessionState::running;
#else
    return false;
#endif
}

bool OpenXRProvider::beginFrame(engine::vr::FrameState& frame)
{
#if CE_HAS_OPENXR
    if (frameBegun_ || !pollEvents()) return false;
    const auto index=frame.frameIndex+1;
    frame={};
    frame.frameIndex=index;
    XrFrameWaitInfo waitInfo{ XR_TYPE_FRAME_WAIT_INFO };
    XrFrameState xrFrame{ XR_TYPE_FRAME_STATE };
    auto session = reinterpret_cast<XrSession>(session_);
    const auto waitFrameResult = xrWaitFrame(session, &waitInfo, &xrFrame);
    if (waitFrameResult != XR_SUCCESS) {
        LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrWaitFrame", waitFrameResult);
        if (waitFrameResult==XR_ERROR_SESSION_LOST || waitFrameResult==XR_ERROR_INSTANCE_LOST)
            state_=engine::vr::SessionState::lost;
        return false;
    }
    XrFrameBeginInfo beginInfo{ XR_TYPE_FRAME_BEGIN_INFO };
    const auto beginFrameResult = xrBeginFrame(session, &beginInfo);
    if (XR_FAILED(beginFrameResult)) {
        LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrBeginFrame", beginFrameResult);
        return false;
    }

    displayTime_ = xrFrame.predictedDisplayTime;
    frame.predictedDisplayTimeSeconds = static_cast<double>(displayTime_) / 1.0e9;
    frame.displayPeriodSeconds = static_cast<double>(xrFrame.predictedDisplayPeriod) / 1.0e9;
    if (spaceChangeTime_ && displayTime_>=spaceChangeTime_) {
        ++spaceGeneration_;
        spaceChangeTime_=0;
    }
    frame.floorOrigin=stage_;
    frame.referenceSpaceGeneration=spaceGeneration_;
    frame.shouldRender = xrFrame.shouldRender == XR_TRUE && beginFrameResult != XR_FRAME_DISCARDED;
    frameBegun_ = true;
    if (!frame.shouldRender)
        return true;
    XrViewLocateInfo locateInfo{ XR_TYPE_VIEW_LOCATE_INFO };
    locateInfo.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    locateInfo.displayTime = xrFrame.predictedDisplayTime;
    locateInfo.space = reinterpret_cast<XrSpace>(space_);
    XrViewState viewState{ XR_TYPE_VIEW_STATE };
    std::array<XrView, 2> views{ XrView{ XR_TYPE_VIEW }, XrView{ XR_TYPE_VIEW } };
    uint32_t count = 0;
    const auto locateResult = xrLocateViews(session, &locateInfo, &viewState, 2, &count, views.data());
    constexpr auto valid=XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    if (XR_FAILED(locateResult) || count!=2 || (viewState.viewStateFlags & valid)!=valid) {
        if (XR_FAILED(locateResult)) LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrLocateViews", locateResult);
        frame.shouldRender=false;
        return true;
    }
    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    constexpr auto headValid=XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    if (XR_SUCCEEDED(xrLocateSpace(reinterpret_cast<XrSpace>(viewSpace_),reinterpret_cast<XrSpace>(space_),displayTime_,&head))
        && (head.locationFlags & headValid)==headValid) {
        frame.headTracked=true;
        frame.head={{head.pose.position.x,head.pose.position.y,head.pose.position.z},
            {head.pose.orientation.x,head.pose.orientation.y,head.pose.orientation.z,head.pose.orientation.w}};
    } else {
        frame.shouldRender=false;
        return true;
    }
    sampleInput(frame);
    for (int eye = 0; eye < 2; ++eye) {
        auto& target = eye == 0 ? frame.leftEye : frame.rightEye;
        target.pose.position = { views[eye].pose.position.x, views[eye].pose.position.y, views[eye].pose.position.z };
        target.pose.orientation = { views[eye].pose.orientation.x, views[eye].pose.orientation.y,
                                    views[eye].pose.orientation.z, views[eye].pose.orientation.w };
        target.frustumTangents = { std::tan(views[eye].fov.angleLeft), std::tan(views[eye].fov.angleRight),
                                   std::tan(views[eye].fov.angleDown), std::tan(views[eye].fov.angleUp) };
        target.renderWidth = eyeSize_[eye].width;
        target.renderHeight = eyeSize_[eye].height;
        fov_[eye * 4 + 0] = views[eye].fov.angleLeft;
        fov_[eye * 4 + 1] = views[eye].fov.angleRight;
        fov_[eye * 4 + 2] = views[eye].fov.angleUp;
        fov_[eye * 4 + 3] = views[eye].fov.angleDown;
        XrSwapchain swapchain = reinterpret_cast<XrSwapchain>(static_cast<std::uintptr_t>(swapchains_[eye]));
        XrSwapchainImageAcquireInfo acquireInfo{ XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO };
        const auto acquireResult = xrAcquireSwapchainImage(swapchain, &acquireInfo, &acquiredImages_[eye]);
        if (acquireResult != XR_SUCCESS) {
            LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrAcquireSwapchainImage", acquireResult);
            endFrameWithoutLayers();
            return false;
        }
        imageAcquired_[eye] = true;
        XrSwapchainImageWaitInfo imageWaitInfo{ XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO };
        imageWaitInfo.timeout = XR_INFINITE_DURATION;
        const auto waitImageResult = xrWaitSwapchainImage(swapchain, &imageWaitInfo);
        if (waitImageResult != XR_SUCCESS) {
            LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrWaitSwapchainImage", waitImageResult);
            endFrameWithoutLayers();
            return false;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffers_[eye]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                               swapchainImages_[eye][acquiredImages_[eye]], 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LogVR("Eye " + std::to_string(eye) + " framebuffer incomplete: status=" +
                  std::to_string(glCheckFramebufferStatus(GL_FRAMEBUFFER)));
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            endFrameWithoutLayers();
            return false;
        }
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        target.renderTarget = framebuffers_[eye];
    }
    return true;
#else
    (void)frame;
    return false;
#endif
}

bool OpenXRProvider::vibrate(int hand,float amplitude,float seconds)
{
#if CE_HAS_OPENXR
    if (hand<0 || hand>1 || state_!=engine::vr::SessionState::running || !actions_[hapticAction]
        || !std::isfinite(amplitude) || !std::isfinite(seconds)) return false;
    XrHapticActionInfo info{XR_TYPE_HAPTIC_ACTION_INFO};
    info.action=reinterpret_cast<XrAction>(actions_[hapticAction]);
    if (XR_FAILED(xrStringToPath(reinterpret_cast<XrInstance>(instance_),
            hand==0 ? "/user/hand/left" : "/user/hand/right",&info.subactionPath))) return false;
    XrHapticVibration vibration{XR_TYPE_HAPTIC_VIBRATION};
    vibration.amplitude=std::clamp(amplitude,0.0f,1.0f);
    vibration.duration=static_cast<XrDuration>(std::clamp(seconds,0.01f,1.0f)*1.0e9);
    vibration.frequency=XR_FREQUENCY_UNSPECIFIED;
    return xrApplyHapticFeedback(reinterpret_cast<XrSession>(session_),&info,
        reinterpret_cast<const XrHapticBaseHeader*>(&vibration))==XR_SUCCESS;
#else
    (void)hand; (void)amplitude; (void)seconds;
    return false;
#endif
}

bool OpenXRProvider::submitFrame(const engine::vr::FrameState& frame)
{
#if CE_HAS_OPENXR
    (void)frame;
    if (!frameBegun_ || session_ == nullptr)
        return false;
    if (!frame.shouldRender)
        return endFrameWithoutLayers();

    std::array<XrCompositionLayerProjectionView, 2> projectionViews{};
    for (int eye = 0; eye < 2; ++eye) {
        projectionViews[eye].type = XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW;
        projectionViews[eye].pose = { { frame.leftEye.pose.orientation.x, frame.leftEye.pose.orientation.y,
                                         frame.leftEye.pose.orientation.z, frame.leftEye.pose.orientation.w },
                                       { frame.leftEye.pose.position.x, frame.leftEye.pose.position.y,
                                         frame.leftEye.pose.position.z } };
        if (eye == 1) {
            projectionViews[eye].pose = { { frame.rightEye.pose.orientation.x, frame.rightEye.pose.orientation.y,
                                             frame.rightEye.pose.orientation.z, frame.rightEye.pose.orientation.w },
                                           { frame.rightEye.pose.position.x, frame.rightEye.pose.position.y,
                                             frame.rightEye.pose.position.z } };
        }
        projectionViews[eye].fov = { fov_[eye * 4 + 0], fov_[eye * 4 + 1], fov_[eye * 4 + 2], fov_[eye * 4 + 3] };
        projectionViews[eye].subImage.swapchain = reinterpret_cast<XrSwapchain>(static_cast<std::uintptr_t>(swapchains_[eye]));
        projectionViews[eye].subImage.imageRect = { { 0, 0 },
                                                     { static_cast<int32_t>(frame.leftEye.renderWidth),
                                                       static_cast<int32_t>(frame.leftEye.renderHeight) } };
        if (eye == 1)
            projectionViews[eye].subImage.imageRect.extent = { static_cast<int32_t>(frame.rightEye.renderWidth),
                                                               static_cast<int32_t>(frame.rightEye.renderHeight) };
    }
    XrCompositionLayerProjection layer{ XR_TYPE_COMPOSITION_LAYER_PROJECTION };
    layer.space = reinterpret_cast<XrSpace>(space_);
    layer.viewCount = 2;
    layer.views = projectionViews.data();
    XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
    endInfo.displayTime = displayTime_;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    const XrCompositionLayerBaseHeader* layers[] = { reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer) };
    endInfo.layerCount = 1;
    endInfo.layers = layers;
    // OpenXR associates the image used by a layer with the most recently
    // released swapchain image. Release each image before ending the frame;
    // ending first leaves the runtime with an unfinished frame and causes it
    // to discard all following frames.
    for (int eye = 0; eye < 2; ++eye) {
        if (imageAcquired_[eye]) {
            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            xrReleaseSwapchainImage(reinterpret_cast<XrSwapchain>(static_cast<std::uintptr_t>(swapchains_[eye])), &releaseInfo);
            imageAcquired_[eye] = false;
        }
    }
    const auto endFrameResult = xrEndFrame(reinterpret_cast<XrSession>(session_), &endInfo);
    if (endFrameResult != XR_SUCCESS)
        LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrEndFrame", endFrameResult);
    const bool success = endFrameResult == XR_SUCCESS;
    frameBegun_ = false;
    return success;
#else
    (void)frame;
    return false;
#endif
}

bool OpenXRProvider::endFrameWithoutLayers()
{
#if CE_HAS_OPENXR
    if (!frameBegun_ || session_ == nullptr)
        return false;
    for (int eye = 0; eye < 2; ++eye) {
        if (imageAcquired_[eye]) {
            XrSwapchainImageReleaseInfo releaseInfo{ XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO };
            const auto releaseResult = xrReleaseSwapchainImage(
                reinterpret_cast<XrSwapchain>(static_cast<std::uintptr_t>(swapchains_[eye])), &releaseInfo);
            if (releaseResult != XR_SUCCESS)
                LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrReleaseSwapchainImage", releaseResult);
            imageAcquired_[eye] = false;
        }
    }
    XrFrameEndInfo endInfo{ XR_TYPE_FRAME_END_INFO };
    endInfo.displayTime = displayTime_;
    endInfo.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    const auto result = xrEndFrame(reinterpret_cast<XrSession>(session_), &endInfo);
    if (result != XR_SUCCESS)
        LogXrResult(reinterpret_cast<XrInstance>(instance_), "xrEndFrame(empty)", result);
    frameBegun_ = false;
    return result == XR_SUCCESS;
#else
    return false;
#endif
}

} // namespace ce::vr
