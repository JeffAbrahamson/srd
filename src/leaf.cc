/*
  Copyright 2011  Jeff Abrahamson

  This file is part of srd.

  srd is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  srd is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with srd.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <assert.h>
#include <iostream>
#include <string>
#include <stdlib.h>
#include <stdexcept>

#include "srd.h"

using namespace srd;
using namespace std;

/*
  If newly created, just decide what our filename is and we're done.
  If we know our filename, then fetch the file contents, decrypt, decompress,
  and deserialize to member variables.  A leaf we're asked to load by
  name must exist:  the root lists it, so if it's gone, the record is
  lost, and we mustn't pass it off as empty.

  We don't have a concept of a leaf with persisted but unloaded data.
  That concept lives in the leaf_proxy class, which creates or destroys
  a leaf object as it sees fit.

  If load == false, we don't actually load the leaf's contents.
  Don't do this.  It's just a hook for removing leaves that we
  haven't loaded.  The only usage should be leaf_proxy::erase().
*/
Leaf::Leaf(const KeyPtr &key, const string base_name, const string dir_name,
           const bool do_load)
    : m_key(key), m_modified(false), m_loaded(false) {
  basename(base_name); // If empty, will be computed for us
  dirname(dir_name);   // If empty, will be computed for us
  if (!exists()) {
    if (do_load && !base_name.empty())
      throw(runtime_error("The file for a record is missing:  \"" +
                          full_path() + "\""));
    // If never persisted, then ok to return empty leaf.
    m_loaded = true;
    return;
  }
  if (!do_load) {
    // Not loading imposes on the client an obligation not
    // to take actions that assume the contents are
    // loaded.  In particular, the client must not ask for
    // the key or the payload.  (We assert that this is
    // respected.)  Dynamic loading causes const problems,
    // the backflips for which seem unreasonable.
    /*
      if(mode(Verbose))
      cout << "Initializing leaf without load." << endl;
    */
    return;
  }
  load();
  validate();
}

/*
  Save ourselves:
  Serialize, compress, encrypt, and persist to the file whose name we know
  from construction time.
*/
Leaf::~Leaf() {
  // Callers commit explicitly; this is a safety net.  A destructor
  // must not throw, so on failure we can only complain.
  try {
    commit();
  } catch (const exception &e) {
    // If the agent went away, the command starts again with the
    // password, and saves the change then.
    if (!agent_failed())
      cerr << "Error:  failed to save a record, recent changes may be "
              "lost:  "
           << e.what() << endl;
  }
}

/*
  Load ourselves from the file.

  It is possible that we reload leaves when we don't need to.  See the
  note at LeafProxy::operator=().  Brief, we're protecting against a
  harder problem of making sure a leaf can't be loaded twice and
  modified separately in two copies.  That problem isn't
  insurmountable, but neither is it currently important to fix in the
  context of srd.
*/
void Leaf::load() {
  if (m_loaded)
    return;
  if (mode(Verbose))
    cout << "Loading leaf:  " << basename() << endl;
  string plain_text = m_key->decrypt(file_contents(), "leaf:" + basename());
  string big_text = decompress(plain_text);
  LeafData leaf_data;
  if (!leaf_data.ParseFromString(big_text)) {
    cerr << "Failed to deserialize leaf." << endl;
    throw(runtime_error("Failed to deserialize leaf"));
  }
  m_node_key = leaf_data.key();
  m_node_payload = leaf_data.payload();
  m_loaded = true;
}

/*
  If we've been modified, then write to our file.
*/
void Leaf::commit() {
  validate();
  if (!m_modified || mode(ReadOnly))
    return;
  LeafData leaf_data;
  leaf_data.set_key(m_node_key);
  leaf_data.set_payload(m_node_payload);
  string big_text;
  if (!leaf_data.SerializeToString(&big_text)) {
    cerr << "Failed to serialize leaf." << endl;
    throw(runtime_error("Failed to serialize leaf."));
  }
  string plain_text = compress(big_text);
  string cipher_text = m_key->encrypt(plain_text, "leaf:" + basename());
  file_contents(cipher_text);
  m_modified = false;
  validate();
  if (mode(Verbose))
    cout << "leaf committed" << endl;
}

/*
  Remove the underlying file.  We mark as unmodified so that we won't
  try to repersist at destruction time.
*/
void Leaf::erase() {
  if (mode(ReadOnly))
    throw(runtime_error("Database is read-only.  Delete not permitted."));
  validate();
  rm();
  m_modified = false;
  validate();
}

/*
  Check that all is in order.  If not, assert and die.
  All should be in order!
*/
void Leaf::validate() {
  assert(m_key);
  assert(basename().size() > 0);
  assert(dirname().size() > 0);
}
