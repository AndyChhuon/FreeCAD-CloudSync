#ifndef FREECAD_SYNCSTATE_H
#define FREECAD_SYNCSTATE_H
#include "map"
#include "set"
#include "string"
#include "fastsignals/connection.h"

namespace App
{
class Document;
class DocumentObject;
class Property;
}  // namespace App

namespace CloudSync
{

struct PropChange
{
    std::string docUid;
    std::string objName;
    std::string objType;   // set on "create" (ie PartDesign::Hole)
    std::string op;        // "create" | "change" | "delete"
    std::string prop;      // property name on "change"
    std::string propType;  // ie App::PropertyLength
    std::string xml;
};

struct DocState
{
    std::set<std::string> created, deleted;
    std::map<std::string, std::set<std::string>> changed;  // obj -> props
    bool applyingRemote = false;
};

class SyncManager
{
public:
    SyncManager();

    SyncManager(const SyncManager&) = delete;
    SyncManager& operator=(const SyncManager&) = delete;

private:
    void onNewObject(const App::DocumentObject& obj);
    void onChangedObject(const App::DocumentObject& obj, const App::Property& prop);
    void onDeletedObject(const App::DocumentObject& obj);
    void onFinishSave(const App::Document& doc, const std::string& file);
    void onDeleteDocument(const App::Document& doc);

    DocState* trackable(const App::DocumentObject& obj);

    // per-document changesets
    std::map<const App::Document*, DocState> states;

    fastsignals::scoped_connection connNewObject;
    fastsignals::scoped_connection connChangedObject;
    fastsignals::scoped_connection connDeletedObject;
    fastsignals::scoped_connection connFinishSave;
    fastsignals::scoped_connection connDeleteDocument;
};

}  // namespace CloudSync

#endif  // FREECAD_SYNCSTATE_H
