#pragma once

// 智能隐藏允许触边唤出，全屏避让则同时禁用鼠标热区和已排队的唤出请求。
class DockVisibility {
public:
    bool FullscreenHidden() const { return m_fullscreenHidden; }
    bool Revealed() const { return m_revealed; }
    bool Pending() const { return m_pending; }
    bool WantsHide() const { return m_fullscreenHidden || m_smartHidden || m_postLaunchHide; }
    bool ShouldShow(bool interacting) const {
        return !m_fullscreenHidden && (!WantsHide() || m_revealed || interacting);
    }

    void SetOcclusion(bool fullscreenHidden, bool smartHidden) {
        m_fullscreenHidden = fullscreenHidden;
        m_smartHidden = smartHidden;
        if (fullscreenHidden) m_postLaunchHide = false;
        if (fullscreenHidden || !WantsHide()) {
            m_revealed = false;
            CancelPending();
            m_cooldownSec = 0.0f;
        }
    }

    void BeginHideAfterLaunch() {
        if (m_fullscreenHidden) return;
        m_postLaunchHide = true;
        m_revealed = true;
        CancelPending();
        m_cooldownSec = 0.0f;
    }

    bool RequestReveal() {
        if (m_fullscreenHidden || !WantsHide() || m_revealed) return false;
        m_pending = true;
        return true;
    }

    void CancelPending() {
        m_pending = false;
        m_holdSec = 0.0f;
    }

    bool RevealDue(float dt, float delaySec) {
        if (!m_pending) return false;
        m_holdSec += dt;
        return m_holdSec >= delaySec;
    }

    bool Reveal() {
        if (m_fullscreenHidden) return false;
        CancelPending();
        m_revealed = true;
        m_postLaunchHide = false;
        m_cooldownSec = 0.0f;
        return true;
    }

    bool StepCooldown(float dt, bool occupied) {
        if (WantsHide() && m_revealed && !occupied) {
            m_cooldownSec += dt;
            if (m_cooldownSec < 0.32f) return true;
            m_revealed = false;
        }
        m_cooldownSec = 0.0f;
        return false;
    }

private:
    bool m_fullscreenHidden = false;
    bool m_smartHidden = false;
    bool m_postLaunchHide = false;
    bool m_revealed = false;
    bool m_pending = false;
    float m_holdSec = 0.0f;
    float m_cooldownSec = 0.0f;
};
