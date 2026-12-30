// Gin's gin_program.cpp with changes, see docs/gin.md.
void Program::loadProcessor (Processor& p)
{
    jassert (fullyLoaded);
    if (! fullyLoaded)
        return;

    auto inst = p.state.getChildWithName ("instance").createCopy();

    p.state.removeAllProperties (nullptr);
    p.state.removeAllChildren (nullptr);

    if (state.isValid())
        p.state.copyPropertiesAndChildrenFrom (state, nullptr);

    if (auto oldInst = p.state.getChildWithName ("instance"); oldInst.isValid())
        p.state.removeChild (oldInst, nullptr);

    if (inst.isValid())
        p.state.addChild (inst, 0, nullptr);

    std::map<gin::Parameter*, float> values; // each is set once: the defaults must not be heard in between
    for (auto pp : p.getPluginParameters())
        values[pp] = pp->getUserDefaultValue();

    for (const auto& s : parameters)
        if (auto pp = p.getParameter (s.uid); pp != nullptr && ! pp->isMetaParameter() && std::isfinite (s.value))
            values[pp] = s.value;

    for (auto pp : p.getPluginParameters())
        if (p.loadingState || ! p.isParamLocked (pp))
            pp->setUserValueNotifingHost (values[pp]);
}

void Program::saveProcessor (Processor& p)
{
    fullyLoaded = true;

    parameters.clear();

    if (p.state.isValid())
        state = p.state.createCopy();
    else
        state = {};

    auto& params = p.getPluginParameters();
    for (auto param : params)
        if (! param->isMetaParameter())
            if (! juce::approximatelyEqual (param->getUserDefaultValue(), param->getUserValue()))
                parameters.add (param->getState());
}

juce::File Program::getPresetFile (juce::File programDir)
{
    if (file.existsAsFile())
        return file;

    return juce::File (programDir.getFullPathName() + "/" + juce::File::createLegalFileName (name) + ".xml"); // getChildFile() takes a leading ~ for an absolute path
}

void Program::loadFromFile (juce::File f, bool loadFully)
{
    file = f;

    juce::XmlDocument doc (f);
    std::unique_ptr<juce::XmlElement> rootE (doc.getDocumentElement());
    if (rootE)
    {
        parameters.clear();

        name = rootE->getStringAttribute ("name").trim();
        author = rootE->getStringAttribute ("author").trim();
        tags = juce::StringArray::fromTokens (rootE->getStringAttribute ("tags"), " ", "");

        if (loadFully)
        {
            fullyLoaded = true;

            if (auto s = rootE->getChildByName ("state"))
            {
                state = juce::ValueTree::fromXml (*s);
            }
            else
            {
                auto stateXml = rootE->getStringAttribute ("valueTree");
                state = juce::ValueTree::fromXml (stateXml);
            }

            auto paramE = rootE->getChildByName ("param");
            while (paramE)
            {
                juce::String uid = paramE->getStringAttribute ("uid");
                float  val = (float) paramE->getDoubleAttribute ("val");

                Parameter::ParamState s;
                s.uid   = uid;
                s.value = val;
                parameters.add (s);

                paramE = paramE->getNextElementWithTagName ("param");
            }
        }
    }
}

void Program::saveToDir (juce::File f)
{
    if (isReadOnly)
        return;

    jassert(fullyLoaded);
    if (! fullyLoaded)
        return;

    std::unique_ptr<juce::XmlElement> rootE (new juce::XmlElement ("state"));

    rootE->setAttribute("name", name);
    rootE->setAttribute ("author", author);
    rootE->setAttribute ("tags", tags.joinIntoString (" "));

    if (auto xml = state.createXml())
        rootE->addChildElement (xml.release());

    for (const auto& s : parameters)
    {
        auto paramE = new juce::XmlElement ("param");

        paramE->setAttribute ("uid", s.uid);
        paramE->setAttribute ("val", s.value);

        rootE->addChildElement (paramE);
    }

    juce::File xmlFile (f.getFullPathName() + "/" + juce::File::createLegalFileName (name.trim()) + ".xml"); // getChildFile() takes a leading ~ for an absolute path
    xmlFile.replaceWithText (rootE->toString());
}

void Program::deleteFromDir (juce::File f)
{
    if (isReadOnly)
        return;

    getPresetFile (f).deleteFile();
    file = juce::File();
}
