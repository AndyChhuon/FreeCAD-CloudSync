#include "SyncState.h"

#include "App/Application.h"
#include "App/Document.h"
#include "App/DocumentObject.h"
#include "App/PropertyGeo.h"
#include "App/ObjectIdentifier.h"
#include "Base/Console.h"
#include "Base/Writer.h"

#include <algorithm>
#include <array>
#include <exception>
#include <string_view>

namespace CloudSync
{
namespace
{

constexpr std::array<std::string_view, 3> skippedProperties {
    "Visibility",  // per-user state
    "FullyConstrained",
    "_ElementMapVersion",
};

bool isSyncable(const App::DocumentObject& obj, const App::Property& prop)
{
    if (prop.testStatus(App::Property::Transient) || prop.testStatus(App::Property::PropTransient)
        || prop.testStatus(App::Property::PropNoPersist)) {
        return false;
    }
    // B-reps
    if (prop.isDerivedFrom<App::PropertyComplexGeoData>()) {
        return false;
    }

    // explicitly skipped props
    const char* name = prop.getName();
    if (name
        && std::find(skippedProperties.begin(), skippedProperties.end(), name)
            != skippedProperties.end()) {
        return false;
    }

    for (const auto& [path, expr] : obj.ExpressionEngine.getExpressions()) {
        if (path.getProperty() == &prop && path.numSubComponents() == 1) {
            return false;
        }
    }
    return true;
}

// Exceptions must never escape a signal slot
template<typename F>
void guarded(const char* where, F&& fn) noexcept
{
    try {
        fn();
    }
    catch (const Base::Exception& e) {
        Base::Console().warning("CloudSync: {} failed: {}\n", where, e.what());
    }
    catch (const std::exception& e) {
        Base::Console().warning("CloudSync: {} failed: {}\n", where, e.what());
    }
    catch (...) {
        Base::Console().warning("CloudSync: {} failed: unknown exception\n", where);
    }
}

std::string toXml(const App::Property& prop)
{
    Base::StringWriter w;
    w.Stream() << "<Content>";
    prop.Save(w);
    w.Stream() << "</Content>";
    return w.getString();
}

std::string nameOf(const App::DocumentObject& obj)
{
    const char* name = obj.getNameInDocument();
    return name ? name : "";
}

}  // namespace

SyncManager::SyncManager()
{
    auto& app = App::GetApplication();
    connNewObject = app.signalNewObject.connect([this](const App::DocumentObject& obj) {
        guarded("onNewObject", [&] { onNewObject(obj); });
    });
    connChangedObject = app.signalChangedObject.connect(
        [this](const App::DocumentObject& obj, const App::Property& prop) {
            guarded("onChangedObject", [&] { onChangedObject(obj, prop); });
        }
    );
    connDeletedObject = app.signalDeletedObject.connect([this](const App::DocumentObject& obj) {
        guarded("onDeletedObject", [&] { onDeletedObject(obj); });
    });
    connFinishSave = app.signalFinishSaveDocument.connect(
        [this](const App::Document& doc, const std::string& file) {
            guarded("onFinishSave", [&] { onFinishSave(doc, file); });
        }
    );
    connDeleteDocument = app.signalDeleteDocument.connect([this](const App::Document& doc) {
        guarded("onDeleteDocument", [&] { onDeleteDocument(doc); });
    });
}
void SyncManager::onNewObject(const App::DocumentObject& obj)
{
    if (auto* state = trackable(obj)) {
        state->created.insert(nameOf(obj));
    }
}
void SyncManager::onChangedObject(const App::DocumentObject& obj, const App::Property& prop)
{
    if (auto* state = trackable(obj); state && isSyncable(obj, prop)) {
        state->changed[nameOf(obj)].insert(prop.getName());
    }
}
void SyncManager::onDeletedObject(const App::DocumentObject& obj)
{
    auto* state = trackable(obj);
    if (!state) {
        return;
    }
    const std::string name = nameOf(obj);
    state->changed.erase(name);
    if (state->created.erase(name) == 0) {
        state->deleted.insert(name);
    }
}
void SyncManager::onFinishSave(const App::Document& doc, const std::string& /*file*/)
{
    auto& state = states[&doc];
    const std::string docUid = doc.Uid.getValueStr();
    std::vector<PropChange> batch;

    auto addProp = [&](const App::DocumentObject& obj, const App::Property& prop) {
        batch.push_back({
            .docUid = docUid,
            .objName = nameOf(obj),
            .objType = "",
            .op = "change",
            .prop = prop.getName(),
            .propType = std::string(prop.getTypeId().getName()),
            .xml = toXml(prop),
        });
    };

    for (const auto& objName : state.created) {
        const auto* obj = doc.getObject(objName.c_str());
        if (!obj) {
            continue;
        }
        batch.push_back({
            .docUid = docUid,
            .objName = objName,
            .objType = std::string(obj->getTypeId().getName()),
            .op = "create",
            .prop = "",
            .propType = "",
            .xml = "",
        });
        std::vector<App::Property*> props;
        obj->getPropertyList(props);
        for (auto* prop : props) {
            if (isSyncable(*obj, *prop)) {
                addProp(*obj, *prop);
            }
        }
        state.changed.erase(objName);  // all props already coverd
    }

    for (const auto& [objName, props] : state.changed) {
        const auto* obj = doc.getObject(objName.c_str());
        if (!obj) {
            continue;
        }
        for (const auto& propName : props) {
            auto* prop = obj->getPropertyByName(propName.c_str());
            if (!prop || !isSyncable(*obj, *prop)) {
                continue;
            }
            addProp(*obj, *prop);
        }
    }

    for (const auto& objName : state.deleted) {
        batch.push_back({
            .docUid = docUid,
            .objName = objName,
            .objType = "",
            .op = "delete",
            .prop = "",
            .propType = "",
            .xml = "",
        });
    }

    Base::Console().message(
        "CloudSync: batch for '{}' (uid {}): {}\n",
        doc.Label.getValue(),
        docUid,
        batch.size()
    );
    state = DocState {};
}
void SyncManager::onDeleteDocument(const App::Document& doc)
{
    states.erase(&doc);
}
DocState* SyncManager::trackable(const App::DocumentObject& obj)
{
    const auto* doc = obj.getDocument();
    if (!doc || !obj.isAttachedToDocument() || doc->testStatus(App::Document::Restoring)
        || doc->testStatus(App::Document::Recomputing) || obj.isRecomputing()) {
        return nullptr;
    }
    auto& state = states[doc];
    return state.applyingRemote ? nullptr : &state;
}
}  // namespace CloudSync