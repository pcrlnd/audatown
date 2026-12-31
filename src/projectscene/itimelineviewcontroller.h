/*
* Audacity: A Digital Audio Editor
*/
#pragma once

namespace au::projectscene {
struct VisibleTimeRange {
    double start = 0.0;
    double span = 0.0;
    bool pinned = false;
    bool follow = false;
};

class ITimelineViewController
{
public:
    virtual ~ITimelineViewController() = default;

    virtual void zoomIn() = 0;
    virtual void zoomOut() = 0;
    virtual void zoomDefault() = 0;
    virtual void zoomToggle() = 0;

    virtual void pageLeft() = 0;
    virtual void pageRight() = 0;

    virtual void fitSelectionToWidth() = 0;
    virtual void fitProjectToWidth() = 0;

    virtual void centerViewOnPlayhead(bool onlyIfPlayheadNotVisible) = 0;
    virtual int trackAreaHeight() const = 0;
    virtual VisibleTimeRange visibleTimeRange() const = 0;
    virtual bool setVisibleTimeRange(double start, double span) = 0;
};
}
